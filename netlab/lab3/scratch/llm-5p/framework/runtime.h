/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NS3LAB_RUNTIME_H
#define NS3LAB_RUNTIME_H
#include "model.h"

#include "ns3/data-rate.h"
#include "ns3/event-id.h"
#include "ns3/mac48-address.h"
#include "ns3/queue-item.h"
#include "ns3/socket.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <queue>

namespace ns3::llmlab
{
/** Per-task execution timestamps, recorded by the teacher executor. */
struct Event
{
    Time start{Seconds(0)};  ///< Start time.
    Time finish{Seconds(0)}; ///< Completion time.
    bool started{false};     ///< Whether launched.
    bool done{false};        ///< Whether completed.
};

/** Actual logical message delivery record, excluding local/zero-byte messages. */
struct Delivery
{
    uint64_t id;      ///< Unique transfer identifier.
    Transfer message; ///< Expected payload and ranks.
    Time sent;        ///< Enqueue time.
    Time received;    ///< Last packet receive time.
};

/** Link parameters for the optional built-in GPU interconnect. */
struct IntraServerConfig
{
    DataRate bandwidth{"1600Gbps"}; ///< Data rate of each GPU-to-switch link.
    Time delay{NanoSeconds(200)};   ///< Propagation delay of each GPU-to-switch link.
};

/** UDP transport over the external fabric with an optional device-level GPU interconnect. */
class UdpNetwork
{
  public:
    /** @param policy Topology and receive implementation.
     * @param config External network settings.
     * @param intraServer Built-in interconnect settings, or empty for external fabric only. */
    UdpNetwork(Policy& policy,
               const NetworkConfig& config,
               std::optional<IntraServerConfig> intraServer = std::nullopt);
    /** Cancel pending sends and detach network callbacks. */
    ~UdpNetwork();
    /** Network callbacks are bound to one instance. @param other Network to copy. */
    UdpNetwork(const UdpNetwork& other) = delete;
    /** @param other Network to copy. @return This network. */
    UdpNetwork& operator=(const UdpNetwork& other) = delete;
    /** @param message Payload to deliver. @param done Receiver completion callback. */
    void Send(Transfer message, std::function<void()> done);
    /** @return Configured topology. */
    const Layout& GetLayout() const;
    /** @return Fabric leaf nodes. */
    const NodeContainer& GetLeaves() const;
    /** @return Fabric spine nodes. */
    const NodeContainer& GetSpines() const;
    /** @return Devices on the built-in intra-server links. */
    const NetDeviceContainer& GetIntraServerDevices() const;
    /** @return Received unique payload bytes across both paths. */
    uint64_t ReceivedBytes() const;
    /** @return Sent payload bytes across both paths. */
    uint64_t SentBytes() const;
    /** @return Received unique payload bytes on the intra-server path. */
    uint64_t IntraServerReceivedBytes() const;
    /** @return Sent payload bytes on the intra-server path. */
    uint64_t IntraServerSentBytes() const;
    /** @return Packets dropped by device, queue disc, or socket. */
    uint64_t Drops() const;
    /** @return Completed network message records. */
    const std::vector<Delivery>& Deliveries() const;
    /** @return Message FCT and payload goodput statistics. */
    const MessageStats& MessageStatistics() const;

  private:
    /** Keeps receive callbacks inactive after teardown, including failed socket setup. */
    struct SocketCallbackLifetime
    {
    };

    /** One outstanding logical transfer. */
    struct Incoming
    {
        Transfer message;            ///< Expected message.
        ReceiveState state;          ///< Receive accounting.
        std::set<uint32_t> observed; ///< Independent teacher packet accounting.
        uint64_t bytes{0};           ///< Independently observed unique payload.
        Time sent;                   ///< Enqueue time.
        std::function<void()> done;  ///< Completion handler.
    };

    /** One outgoing message being packetized. */
    struct Outgoing
    {
        uint64_t id;                   ///< Transfer ID.
        Transfer message;              ///< Payload and destination.
        uint64_t offset;               ///< Bytes already sent.
        uint32_t chunk;                ///< Next packet index.
        std::vector<uint32_t> packets; ///< Packet payload plan returned by the policy.
    };

    /** FIFO and pacing state of one worker interface. */
    struct Sender
    {
        std::deque<Outgoing> queue; ///< Messages awaiting transmission.
        EventId pumpEvent;         ///< Next scheduled pump, if any.
        bool pumping{false};       ///< Whether a pump is running or scheduled.
    };

    /** Transport state shared by workers on one kind of path. */
    struct Path
    {
        DataRate bandwidth;          ///< Per-worker link rate used for pacing.
        std::vector<Sender> senders; ///< Independent sender per worker.
        uint64_t sent{0};            ///< Sent payload bytes.
        uint64_t received{0};        ///< Received unique payload bytes.
    };

    /** Build the external fabric and register its endpoints and traces. */
    void InstallExternal();
    /** Install the independent intra-server switch and device links for each server.
     * @param config Built-in interconnect settings. */
    void InstallIntraServer(const IntraServerConfig& config);
    /** Cancel pending sends and detach callbacks registered so far. */
    void Disconnect();
    /** @param message Message endpoints.
     * @return Whether to use the built-in interconnect. */
    bool UsesIntraServer(const Transfer& message) const;
    /** @param socket Ready receiver socket. */
    void Read(Ptr<Socket> socket);
    /** Receive a packet on a worker's built-in intra-server device.
     * @param device Receiver device.
     * @param packet Received packet.
     * @param protocol Protocol number.
     * @param source Sender address.
     * @param destination Destination address.
     * @param type Packet classification. */
    void ReadIntraServer(Ptr<NetDevice> device,
                         Ptr<const Packet> packet,
                         uint16_t protocol,
                         const Address& source,
                         const Address& destination,
                         NetDevice::PacketType type);
    /** Forward a packet on the switch port for its destination GPU.
     * @param device Ingress device.
     * @param packet Received packet.
     * @param protocol Protocol number.
     * @param source Sender address.
     * @param destination Destination address.
     * @param type Packet classification. */
    void ForwardIntraServer(Ptr<NetDevice> device,
                            Ptr<const Packet> packet,
                            uint16_t protocol,
                            const Address& source,
                            const Address& destination,
                            NetDevice::PacketType type);
    /** Account for one packet and finish the message once it is complete.
     * @param packet Packet with the lab framing.
     * @param receiver Receiving worker node.
     * @param intraServer Whether this packet arrived on the intra-server device. */
    void HandlePacket(Ptr<Packet> packet, Ptr<Node> receiver, bool intraServer);
    /** @param rank Worker whose sender is ready.
     * @param intraServer Whether this sender uses the intra-server path. */
    void Pump(uint32_t rank, bool intraServer);
    /** @param packet Dropped packet. */
    void Drop(Ptr<const Packet> packet);
    /** @param item Packet discarded by a traffic-control queue. */
    void QueueDrop(Ptr<const QueueDiscItem> item);
    /** @param complete Whether this is a completion. @param id Message ID.
     * @param message Payload and endpoints. */
    void RecordMessageEvent(bool complete, uint64_t id, Transfer message);
    Policy& m_policy;                        ///< Selected implementation.
    NetworkConfig m_config;                  ///< Network parameters.
    NodeContainer m_workers;                 ///< Worker nodes.
    NodeContainer m_leaves;                  ///< Leaf routing nodes.
    NodeContainer m_spines;                  ///< Spine routing nodes.
    Layout m_layout;                         ///< Topology returned by the policy.
    NodeContainer m_intraSwitches;           ///< Built-in switches, one per logical server.
    NetDeviceContainer m_intraDevices;       ///< Built-in intra-server link-end devices.
    std::vector<Ptr<NetDevice>> m_intraPorts;  ///< Worker-side devices indexed by rank.
    std::map<Mac48Address, Ptr<NetDevice>> m_intraEgress; ///< Switch port for each worker address.
    std::vector<Ptr<Socket>> m_sockets;      ///< Bound UDP sockets.
    /** Lifetime token for the receive callback passed to the socket policy. */
    std::shared_ptr<SocketCallbackLifetime> m_socketLifetime;
    Path m_external;                         ///< State for the external fabric.
    Path m_intra;                            ///< State for the intra-server interconnect.
    std::map<uint64_t, Incoming> m_in;       ///< Outstanding receiver state.
    std::vector<Delivery> m_deliveries;      ///< Independent completed message log.
    Ptr<MessageTrace> m_messageTrace;        ///< Application-level event sources.
    MessageStats m_messageStats;             ///< Message FCT and goodput records.
    uint64_t m_next{1};                      ///< Next unique transfer ID.
    uint64_t m_drops{0};                     ///< Observed drop counter.
};

/** Supplied dependency executor, with either packet delivery or fixed-delay communication. */
class Executor
{
  public:
    using ComputeScales = std::map<uint32_t, uint32_t>; ///< Positive duration multiplier per rank.
    /** @param graph Immutable graph. @param policy Collective implementation.
     * @param network Packet backend, or null for independent strategy tests.
     * @param scales Fixed compute multipliers; unspecified ranks use one. */
    Executor(const Graph& graph,
             Policy& policy,
             UdpNetwork* network = nullptr,
             ComputeScales scales = {});
    /** Cancel unfinished tasks and invalidate their delivery callbacks. */
    ~Executor();
    /** Scheduled task completions are bound to one instance. @param other Executor to copy. */
    Executor(const Executor& other) = delete;
    /** @param other Executor to copy. @return This executor. */
    Executor& operator=(const Executor& other) = delete;
    /** Execute until completion or the deadline. @param limit Relative simulated deadline. */
    void Run(Time limit = Seconds(1));
    /** @return Whether every graph task completed. */
    bool Complete() const;
    /** @return Per-task timestamps. */
    const std::vector<Event>& Events() const;
    /** @param id Compute task index. @return Duration after applying its worker multiplier. */
    Time ComputeDuration(TaskId id) const;

  private:
    /** Token held only by the executor while it can receive delivery notifications. */
    struct CallbackLifetime
    {
    };

    /** Queue that selects the smallest task ID first. */
    using ReadyQueue = std::priority_queue<TaskId, std::vector<TaskId>, std::greater<TaskId>>;

    /** Launch ready tasks without allowing compute overlap on a worker. */
    void Launch();
    /** @param id Task to complete. @param delay Time until completion. */
    void ScheduleFinish(TaskId id, Time delay);
    /** @param done Delivery or round completion handler.
     * @return Handler that runs only while the executor exists. */
    std::function<void()> WhileAlive(std::function<void()> done) const;
    /** @param id Task that just completed. */
    void Finish(TaskId id);
    /** @param id Collective task. @param round Round within the collective. */
    void CollectiveStep(TaskId id, uint32_t round);
    /** @param messages Concurrent sends. @param done Round completion handler. */
    void SendRound(Round messages, std::function<void()> done);
    const Graph& m_graph;        ///< Immutable graph reference.
    Policy& m_policy;            ///< Selected policy.
    UdpNetwork* m_network;       ///< Optional packet backend.
    std::vector<Event> m_events; ///< Independent task timestamps.
    std::vector<size_t> m_remainingDeps; ///< Number of unfinished predecessors per task.
    std::vector<std::vector<TaskId>> m_dependents; ///< Successors indexed by predecessor ID.
    ReadyQueue m_ready; ///< Tasks to consider for launch in task ID order.
    std::set<uint32_t> m_busy;   ///< Workers currently computing.
    std::map<uint32_t, ReadyQueue> m_waitingComputes; ///< Ready computations waiting for a worker.
    ComputeScales m_computeScales; ///< Fixed worker speed differences, without random jitter.
    std::map<TaskId, EventId> m_pendingFinishes; ///< Locally scheduled task completions.
    /** Lifetime token for outstanding delivery callbacks. */
    std::shared_ptr<CallbackLifetime> m_lifetime{std::make_shared<CallbackLifetime>()};
};
} // namespace ns3::llmlab
#endif
