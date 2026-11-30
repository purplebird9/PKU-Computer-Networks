/* SPDX-License-Identifier: GPL-2.0-only */
#include "runtime.h"

#include "ns3/core-module.h"
#include "ns3/ipv4-header.h"
#include "ns3/point-to-point-module.h"
#include "ns3/ppp-header.h"
#include "ns3/simple-net-device-helper.h"
#include "ns3/simple-net-device.h"
#include "ns3/traffic-control-module.h"
#include "ns3/udp-header.h"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace ns3::llmlab
{
namespace
{
constexpr uint16_t INTRA_SERVER_PROTOCOL = 0x88b5; ///< Local experimental protocol number.
} // namespace

/** Supplied wire framing; payload sizes come from the policy packetization plan. */
class WireHeader : public Header
{
  public:
    /** @return Header runtime type. */
    static TypeId GetTypeId()
    {
        static TypeId tid =
            TypeId("ns3::llmlab::WireHeader").SetParent<Header>().AddConstructor<WireHeader>();
        return tid;
    }

    TypeId GetInstanceTypeId() const override
    {
        return GetTypeId();
    }

    uint32_t GetSerializedSize() const override
    {
        return 16;
    }

    void Serialize(Buffer::Iterator it) const override
    {
        it.WriteHtonU64(id);
        it.WriteHtonU32(chunk);
        it.WriteHtonU32(bytes);
    }

    uint32_t Deserialize(Buffer::Iterator it) override
    {
        id = it.ReadNtohU64();
        chunk = it.ReadNtohU32();
        bytes = it.ReadNtohU32();
        return 16;
    }

    void Print(std::ostream& os) const override
    {
        os << id << ":" << chunk;
    }

    uint64_t id{0};    ///< Logical message ID.
    uint32_t chunk{0}; ///< Packet index within the message.
    uint32_t bytes{0}; ///< Packet payload size.
};

UdpNetwork::UdpNetwork(Policy& policy,
                       const NetworkConfig& config,
                       std::optional<IntraServerConfig> intraServer)
    : m_policy(policy),
      m_config(config)
{
    if (config.workers == 0 || config.workers > 32 || config.leaves == 0 || config.leaves > 16 ||
        config.spines == 0 || config.spines > 8)
    {
        throw std::invalid_argument("Unsupported leaf-spine dimensions");
    }
    if (config.gpusPerServer > 8 || !std::has_single_bit(config.gpusPerServer))
    {
        throw std::invalid_argument("GPUs per server must be 1, 2, 4, or 8");
    }
    if (config.workers % config.gpusPerServer != 0)
    {
        throw std::invalid_argument("Worker count must be a multiple of GPUs per server");
    }
    if (config.externalPacingFactor == 0)
    {
        throw std::invalid_argument("External pacing factor must be positive");
    }
    uint32_t servers = config.workers / config.gpusPerServer;
    if ((config.mode == AccessMode::ServerGrouped && servers > config.leaves) ||
        (config.mode == AccessMode::RailOptimized && config.gpusPerServer > config.leaves) ||
        (config.mode != AccessMode::ServerGrouped && config.mode != AccessMode::RailOptimized))
    {
        throw std::invalid_argument("Insufficient leaves or invalid endpoint placement mode");
    }
    try
    {
        InstallExternal();
        if (intraServer)
        {
            InstallIntraServer(*intraServer);
        }
    }
    catch (...)
    {
        Disconnect();
        throw;
    }
}

void
UdpNetwork::InstallExternal()
{
    m_workers.Create(m_config.workers);
    m_leaves.Create(m_config.leaves);
    m_spines.Create(m_config.spines);
    m_layout = m_policy.Topology(m_workers, m_leaves, m_spines, m_config);
    if (m_layout.addresses.size() != m_config.workers)
    {
        throw std::runtime_error("Topology must return one address per worker");
    }
    for (auto leaf = m_leaves.Begin(); leaf != m_leaves.End(); ++leaf)
    {
        auto router = (*leaf)->GetObject<Ipv4GlobalRouter>();
        if (!router || !router->GetRoutingProtocol())
        {
            throw std::runtime_error("Leaf must use IPv4 global routing");
        }
        router->GetRoutingProtocol()->SetAttribute("FlowBasedEcmpRouting", BooleanValue(true));
    }
    m_external.bandwidth = DataRate(m_config.bandwidth);
    m_external.senders.resize(m_config.workers);
    m_sockets.reserve(m_config.workers);
    m_socketLifetime = std::make_shared<SocketCallbackLifetime>();
    Callback<void, Ptr<Socket>> receive(
        [this, lifetime = std::weak_ptr(m_socketLifetime)](Ptr<Socket> socket) {
            if (!lifetime.expired())
            {
                Read(socket);
            }
        });
    for (uint32_t i = 0; i < m_config.workers; ++i)
    {
        auto socket = m_policy.OpenSocket(m_workers.Get(i), 9000, receive);
        if (!socket)
        {
            throw std::runtime_error("OpenSocket must return a UDP endpoint");
        }
        m_sockets.push_back(socket);
        socket->TraceConnectWithoutContext("Drop", MakeCallback(&UdpNetwork::Drop, this));
    }
    m_messageTrace = CreateObject<MessageTrace>();
    if (!m_policy.AttachMessageTrace(
            m_messageTrace,
            MakeCallback(&UdpNetwork::RecordMessageEvent, this).Bind(false),
            MakeCallback(&UdpNetwork::RecordMessageEvent, this).Bind(true)))
    {
        throw std::runtime_error("Message trace connection failed");
    }
    for (auto it = m_layout.devices.Begin(); it != m_layout.devices.End(); ++it)
    {
        auto device = DynamicCast<PointToPointNetDevice>(*it);
        if (!device || !device->GetNode())
        {
            throw std::runtime_error("Expected point-to-point devices");
        }
        device->TraceConnectWithoutContext("MacTxDrop", MakeCallback(&UdpNetwork::Drop, this));
        device->TraceConnectWithoutContext("PhyRxDrop", MakeCallback(&UdpNetwork::Drop, this));
        auto traffic = device->GetNode()->GetObject<TrafficControlLayer>();
        auto queue = traffic ? traffic->GetRootQueueDiscOnDevice(device) : nullptr;
        if (queue)
        {
            queue->TraceConnectWithoutContext("Drop", MakeCallback(&UdpNetwork::QueueDrop, this));
        }
    }
}

void
UdpNetwork::InstallIntraServer(const IntraServerConfig& config)
{
    if (config.bandwidth.GetBitRate() == 0 || !config.delay.IsStrictlyPositive())
    {
        throw std::invalid_argument("Intra-server link rate and delay must be positive");
    }
    const uint32_t workers = m_workers.GetN();
    const uint32_t gpusPerServer = m_config.gpusPerServer;
    m_intra.bandwidth = config.bandwidth;
    m_intra.senders.resize(workers);

    m_intraSwitches.Create(workers / gpusPerServer);
    SimpleNetDeviceHelper link;
    link.SetNetDevicePointToPointMode(true);
    link.SetDeviceAttribute("DataRate", DataRateValue(config.bandwidth));
    link.SetChannelAttribute("Delay", TimeValue(config.delay));
    link.SetQueue("ns3::DropTailQueue<Packet>", "MaxSize", StringValue("65536p"));
    auto read = MakeCallback(&UdpNetwork::ReadIntraServer, this);
    auto drop = MakeCallback(&UdpNetwork::Drop, this);
    for (uint32_t rank = 0; rank < workers; ++rank)
    {
        auto worker = m_workers.Get(rank);
        auto sw = m_intraSwitches.Get(rank / gpusPerServer);
        auto devices = link.Install(NodeContainer(worker, sw));
        auto port = devices.Get(0);
        auto egress = devices.Get(1);
        m_intraPorts.push_back(port);
        m_intraEgress.emplace(Mac48Address::ConvertFrom(port->GetAddress()), egress);
        m_intraDevices.Add(devices);
        worker->RegisterProtocolHandler(read, INTRA_SERVER_PROTOCOL, port);
        for (auto device = devices.Begin(); device != devices.End(); ++device)
        {
            auto intra = DynamicCast<SimpleNetDevice>(*device);
            intra->GetQueue()->TraceConnectWithoutContext("Drop", drop);
            intra->TraceConnectWithoutContext("PhyRxDrop", drop);
            intra->TraceConnectWithoutContext("MacRxDrop", drop);
        }
    }
    auto forward = MakeCallback(&UdpNetwork::ForwardIntraServer, this);
    for (auto sw = m_intraSwitches.Begin(); sw != m_intraSwitches.End(); ++sw)
    {
        (*sw)->RegisterProtocolHandler(forward, INTRA_SERVER_PROTOCOL, nullptr, true);
    }
}

UdpNetwork::~UdpNetwork()
{
    Disconnect();
}

void
UdpNetwork::Disconnect()
{
    m_socketLifetime.reset();
    for (auto* path : {&m_external, &m_intra})
    {
        for (auto& sender : path->senders)
        {
            sender.pumpEvent.Cancel();
        }
    }
    auto drop = MakeCallback(&UdpNetwork::Drop, this);
    for (auto socket : m_sockets)
    {
        socket->SetRecvCallback(MakeNullCallback<void, Ptr<Socket>>());
        socket->TraceDisconnectWithoutContext("Drop", drop);
        socket->Close();
    }
    if (m_messageTrace)
    {
        m_messageTrace->TraceDisconnectWithoutContext(
            "MessageStart", MakeCallback(&UdpNetwork::RecordMessageEvent, this).Bind(false));
        m_messageTrace->TraceDisconnectWithoutContext(
            "MessageComplete", MakeCallback(&UdpNetwork::RecordMessageEvent, this).Bind(true));
    }
    for (auto it = m_layout.devices.Begin(); it != m_layout.devices.End(); ++it)
    {
        auto device = DynamicCast<PointToPointNetDevice>(*it);
        if (!device)
        {
            continue;
        }
        device->TraceDisconnectWithoutContext("MacTxDrop", drop);
        device->TraceDisconnectWithoutContext("PhyRxDrop", drop);
        auto node = device->GetNode();
        auto traffic = node ? node->GetObject<TrafficControlLayer>() : nullptr;
        auto queue = traffic ? traffic->GetRootQueueDiscOnDevice(device) : nullptr;
        if (queue)
        {
            queue->TraceDisconnectWithoutContext("Drop", MakeCallback(&UdpNetwork::QueueDrop, this));
        }
    }
    if (!m_intraPorts.empty())
    {
        auto read = MakeCallback(&UdpNetwork::ReadIntraServer, this);
        for (auto worker = m_workers.Begin(); worker != m_workers.End(); ++worker)
        {
            (*worker)->UnregisterProtocolHandler(read);
        }
        auto forward = MakeCallback(&UdpNetwork::ForwardIntraServer, this);
        for (auto sw = m_intraSwitches.Begin(); sw != m_intraSwitches.End(); ++sw)
        {
            (*sw)->UnregisterProtocolHandler(forward);
        }
        for (auto device = m_intraDevices.Begin(); device != m_intraDevices.End(); ++device)
        {
            auto intra = DynamicCast<SimpleNetDevice>(*device);
            if (auto queue = intra->GetQueue())
            {
                queue->TraceDisconnectWithoutContext("Drop", drop);
            }
            intra->TraceDisconnectWithoutContext("PhyRxDrop", drop);
            intra->TraceDisconnectWithoutContext("MacRxDrop", drop);
        }
    }
}

void
UdpNetwork::Drop(Ptr<const Packet>)
{
    ++m_drops;
}

void
UdpNetwork::QueueDrop(Ptr<const QueueDiscItem>)
{
    ++m_drops;
}

void
UdpNetwork::RecordMessageEvent(bool complete, uint64_t id, Transfer message)
{
    m_policy.RecordMessage(m_messageStats, id, message, complete);
}

bool
UdpNetwork::UsesIntraServer(const Transfer& message) const
{
    return !m_intraPorts.empty() &&
           message.src / m_config.gpusPerServer == message.dst / m_config.gpusPerServer;
}

void
UdpNetwork::Send(Transfer message, std::function<void()> done)
{
    if (message.src >= m_workers.GetN() || message.dst >= m_workers.GetN())
    {
        throw std::invalid_argument("Message rank outside topology");
    }
    if (message.bytes == 0 || message.src == message.dst)
    {
        Simulator::ScheduleNow(std::move(done));
        return;
    }
    auto packets = m_policy.Packetize(message.bytes, 1024);
    uint64_t planned = 0;
    for (auto size : packets)
    {
        if (size == 0 || size > 1024)
        {
            throw std::runtime_error("Invalid packet payload size");
        }
        planned += size;
    }
    if (planned != message.bytes)
    {
        throw std::runtime_error("Packet plan must cover the complete message");
    }
    uint64_t id = m_next++;
    m_in.emplace(id, Incoming{message, {}, {}, 0, Simulator::Now(), std::move(done)});
    bool intraServer = UsesIntraServer(message);
    auto& path = intraServer ? m_intra : m_external;
    auto& sender = path.senders[message.src];
    sender.queue.push_back({id, message, 0, 0, std::move(packets)});
    m_messageTrace->Start(id, message);
    if (!sender.pumping)
    {
        sender.pumping = true;
        sender.pumpEvent = Simulator::ScheduleNow(&UdpNetwork::Pump, this, message.src, intraServer);
    }
}

void
UdpNetwork::Pump(uint32_t rank, bool intraServer)
{
    auto& path = intraServer ? m_intra : m_external;
    auto& sender = path.senders[rank];
    sender.pumpEvent = {};
    if (sender.queue.empty())
    {
        sender.pumping = false;
        return;
    }
    auto& out = sender.queue.front();
    uint32_t bytes = out.packets.at(out.chunk);
    WireHeader header;
    header.id = out.id;
    header.chunk = out.chunk++;
    header.bytes = bytes;
    auto packet = Create<Packet>(bytes);
    packet->AddHeader(header);
    auto packetBytes = packet->GetSize();
    Time interval;
    if (intraServer)
    {
        auto destination = m_intraPorts[out.message.dst]->GetAddress();
        if (!m_intraPorts[rank]->Send(packet, destination, INTRA_SERVER_PROTOCOL))
        {
            throw std::runtime_error("Intra-server device send failed");
        }
        interval = path.bandwidth.CalculateBytesTxTime(packetBytes);
    }
    else
    {
        auto destination = InetSocketAddress(m_layout.addresses.at(out.message.dst), 9000);
        auto sent = m_sockets[rank]->SendTo(packet, 0, destination);
        if (sent != static_cast<int>(packetBytes))
        {
            throw std::runtime_error("UDP SendTo failed");
        }
        // The external path uses unfragmented UDP over IPv4 with PPP framing.
        static const uint32_t overhead = UdpHeader{}.GetSerializedSize() +
                                         Ipv4Header{}.GetSerializedSize() +
                                         PppHeader{}.GetSerializedSize();
        interval = path.bandwidth.CalculateBytesTxTime(packetBytes + overhead) *
                   m_config.externalPacingFactor;
    }
    path.sent += bytes;
    out.offset += bytes;
    if (out.offset == out.message.bytes)
    {
        sender.queue.pop_front();
    }
    sender.pumpEvent = Simulator::Schedule(interval, &UdpNetwork::Pump, this, rank, intraServer);
}

void
UdpNetwork::Read(Ptr<Socket> socket)
{
    while (auto packet = socket->Recv())
    {
        HandlePacket(packet, socket->GetNode(), false);
    }
}

void
UdpNetwork::ReadIntraServer(Ptr<NetDevice> device,
                            Ptr<const Packet> packet,
                            uint16_t,
                            const Address&,
                            const Address&,
                            NetDevice::PacketType)
{
    HandlePacket(packet->Copy(), device->GetNode(), true);
}

void
UdpNetwork::ForwardIntraServer(Ptr<NetDevice> device,
                               Ptr<const Packet> packet,
                               uint16_t protocol,
                               const Address& source,
                               const Address& destination,
                               NetDevice::PacketType)
{
    auto port = m_intraEgress.find(Mac48Address::ConvertFrom(destination));
    if (port == m_intraEgress.end() || port->second->GetNode() != device->GetNode())
    {
        throw std::runtime_error("Unknown destination on intra-server switch");
    }
    if (!port->second->SendFrom(packet->Copy(), source, destination, protocol))
    {
        throw std::runtime_error("Intra-server switch send failed");
    }
}

void
UdpNetwork::HandlePacket(Ptr<Packet> packet, Ptr<Node> receiver, bool intraServer)
{
    WireHeader header;
    if (packet->GetSize() < header.GetSerializedSize())
    {
        throw std::runtime_error("Truncated lab packet");
    }
    packet->RemoveHeader(header);
    auto found = m_in.find(header.id);
    if (found == m_in.end())
    {
        return;
    }
    auto& incoming = found->second;
    if (receiver != m_workers.Get(incoming.message.dst) || header.bytes != packet->GetSize() ||
        intraServer != UsesIntraServer(incoming.message))
    {
        throw std::runtime_error("Wrong receiver or path, or corrupt lab header");
    }
    if (incoming.observed.insert(header.chunk).second)
    {
        incoming.bytes += header.bytes;
        auto& path = intraServer ? m_intra : m_external;
        path.received += header.bytes;
    }
    if (m_policy.Receive(incoming.state, header.chunk, header.bytes, incoming.message.bytes))
    {
        if (incoming.bytes != incoming.message.bytes)
        {
            throw std::runtime_error("Premature receive completion");
        }
        m_deliveries.push_back({header.id, incoming.message, incoming.sent, Simulator::Now()});
        m_messageTrace->Complete(header.id, incoming.message);
        auto done = std::move(incoming.done);
        m_in.erase(found);
        Simulator::ScheduleNow(std::move(done));
    }
}

const Layout&
UdpNetwork::GetLayout() const
{
    return m_layout;
}

const NodeContainer&
UdpNetwork::GetLeaves() const
{
    return m_leaves;
}

const NodeContainer&
UdpNetwork::GetSpines() const
{
    return m_spines;
}

const NetDeviceContainer&
UdpNetwork::GetIntraServerDevices() const
{
    return m_intraDevices;
}

uint64_t
UdpNetwork::ReceivedBytes() const
{
    return m_external.received + m_intra.received;
}

uint64_t
UdpNetwork::SentBytes() const
{
    return m_external.sent + m_intra.sent;
}

uint64_t
UdpNetwork::IntraServerReceivedBytes() const
{
    return m_intra.received;
}

uint64_t
UdpNetwork::IntraServerSentBytes() const
{
    return m_intra.sent;
}

uint64_t
UdpNetwork::Drops() const
{
    return m_drops;
}

const std::vector<Delivery>&
UdpNetwork::Deliveries() const
{
    return m_deliveries;
}

const MessageStats&
UdpNetwork::MessageStatistics() const
{
    return m_messageStats;
}

Executor::Executor(const Graph& graph,
                   Policy& policy,
                   UdpNetwork* network,
                   ComputeScales scales)
    : m_graph(graph),
      m_policy(policy),
      m_network(network),
      m_events(graph.Tasks().size()),
      m_remainingDeps(m_events.size()),
      m_dependents(m_events.size()),
      m_computeScales(std::move(scales))
{
    for (const auto& [rank, multiplier] : m_computeScales)
    {
        (void)rank;
        if (multiplier == 0)
        {
            throw std::invalid_argument("Compute duration multipliers must be positive");
        }
    }
    const auto& tasks = graph.Tasks();
    for (TaskId id = 0; id < tasks.size(); ++id)
    {
        const auto& deps = tasks[id].deps;
        m_remainingDeps[id] = deps.size();
        for (TaskId dep : deps)
        {
            m_dependents[dep].push_back(id);
        }
        if (deps.empty())
        {
            m_ready.push(id);
        }
    }
}

Executor::~Executor()
{
    m_lifetime.reset();
    for (const auto& [id, event] : m_pendingFinishes)
    {
        Simulator::Cancel(event);
    }
}

void
Executor::Run(Time limit)
{
    Launch();
    Simulator::Stop(limit);
    Simulator::Run();
}

bool
Executor::Complete() const
{
    return std::all_of(m_events.begin(), m_events.end(), [](const auto& e) { return e.done; });
}

const std::vector<Event>&
Executor::Events() const
{
    return m_events;
}

Time
Executor::ComputeDuration(TaskId id) const
{
    const auto& task = m_graph.Tasks().at(id);
    if (task.kind != Kind::Compute)
    {
        throw std::invalid_argument("Expected a compute task");
    }
    auto found = m_computeScales.find(task.group.at(0));
    return task.duration * (found == m_computeScales.end() ? 1 : found->second);
}

void
Executor::Launch()
{
    while (!m_ready.empty())
    {
        TaskId id = m_ready.top();
        m_ready.pop();
        auto& event = m_events[id];
        const auto& task = m_graph.Tasks()[id];
        if (task.kind == Kind::Compute && m_busy.contains(task.group.at(0)))
        {
            m_waitingComputes[task.group.at(0)].push(id);
            continue;
        }
        event.started = true;
        event.start = Simulator::Now();
        if (task.kind == Kind::Compute)
        {
            m_busy.insert(task.group.at(0));
            ScheduleFinish(id, ComputeDuration(id));
        }
        else if (!m_network)
        {
            // Fixed backend: every communication takes 7 us; keep in sync with README.
            ScheduleFinish(id, MicroSeconds(7));
        }
        else if (task.kind == Kind::Send)
        {
            m_network->Send(task.transfer, WhileAlive([this, id] { Finish(id); }));
        }
        else
        {
            CollectiveStep(id, 0);
        }
    }
}

void
Executor::ScheduleFinish(TaskId id, Time delay)
{
    m_pendingFinishes.emplace(id, Simulator::Schedule(delay, &Executor::Finish, this, id));
}

std::function<void()>
Executor::WhileAlive(std::function<void()> done) const
{
    return [lifetime = std::weak_ptr(m_lifetime), done = std::move(done)] {
        if (!lifetime.expired())
        {
            done();
        }
    };
}

void
Executor::Finish(TaskId id)
{
    m_pendingFinishes.erase(id);
    auto& event = m_events.at(id);
    if (event.done)
    {
        throw std::runtime_error("Task completed twice");
    }
    event.done = true;
    event.finish = Simulator::Now();
    const auto& task = m_graph.Tasks()[id];
    if (task.kind == Kind::Compute)
    {
        uint32_t rank = task.group.at(0);
        m_busy.erase(rank);
        auto waiting = m_waitingComputes.find(rank);
        if (waiting != m_waitingComputes.end())
        {
            // Only the first waiting computation can compete with newly ready tasks for this rank.
            m_ready.push(waiting->second.top());
            waiting->second.pop();
            if (waiting->second.empty())
            {
                m_waitingComputes.erase(waiting);
            }
        }
    }
    for (TaskId dependent : m_dependents[id])
    {
        if (--m_remainingDeps[dependent] == 0)
        {
            m_ready.push(dependent);
        }
    }
    Launch();
}

void
Executor::SendRound(Round messages, std::function<void()> done)
{
    if (messages.empty())
    {
        Simulator::ScheduleNow(std::move(done));
        return;
    }
    auto left = std::make_shared<size_t>(messages.size());
    for (auto message : messages)
    {
        m_network->Send(message, [left, done] {
            if (--*left == 0)
            {
                done();
            }
        });
    }
}

void
Executor::CollectiveStep(TaskId id, uint32_t round)
{
    const auto& task = m_graph.Tasks()[id];
    uint32_t n = task.group.size();
    uint32_t rounds = (n - 1) * (task.kind == Kind::AllReduce ? 2 : 1);
    if (round == rounds)
    {
        ScheduleFinish(id, Seconds(0));
        return;
    }
    Round messages;
    if (task.kind == Kind::AllToAllV)
    {
        messages = m_policy.AllToAll(task.group, task.matrix, round);
    }
    else if (task.kind == Kind::ReduceScatter || (task.kind == Kind::AllReduce && round < n - 1))
    {
        messages = m_policy.ReduceScatter(task.group, task.bytes, round);
    }
    else
    {
        auto step = task.kind == Kind::AllReduce ? round - (n - 1) : round;
        messages = m_policy.AllGather(task.group, task.bytes, step);
    }
    SendRound(std::move(messages), WhileAlive([this, id, round] { CollectiveStep(id, round + 1); }));
}
} // namespace ns3::llmlab
