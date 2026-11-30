/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NS3LAB_TEST_SUPPORT_H
#define NS3LAB_TEST_SUPPORT_H
#include "framework/runtime.h"

#include "ns3/core-module.h"
#include "ns3/point-to-point-module.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <gtest/gtest.h>
#include <numeric>

namespace ns3::llmlab
{
/** @param policy Topology implementation. @param config Valid fabric dimensions and placement. */
inline void
CheckFabric(Policy& policy, const NetworkConfig& config)
{
    NodeContainer workers, leaves, spines;
    workers.Create(config.workers);
    leaves.Create(config.leaves);
    spines.Create(config.spines);
    auto layout = policy.Topology(workers, leaves, spines, config);
    ASSERT_EQ(layout.addresses.size(), config.workers);
    ASSERT_EQ(layout.devices.GetN(), 2 * (config.workers + config.leaves * config.spines));
    using Edge = std::pair<uint32_t, uint32_t>;
    auto edge = [](Ptr<Node> a, Ptr<Node> b) -> Edge {
        return std::minmax(a->GetId(), b->GetId());
    };
    std::set<Edge> expected, actual;
    std::set<uint32_t> workerIds;
    std::vector<uint32_t> accessCounts(config.leaves);
    auto address = [](Ptr<NetDevice> device, Ipv4Address expectedAddress) {
        auto ipv4 = device->GetNode()->GetObject<Ipv4>();
        ASSERT_TRUE(ipv4);
        int32_t index = ipv4->GetInterfaceForDevice(device);
        ASSERT_GE(index, 0);
        ASSERT_GT(ipv4->GetNAddresses(index), 0);
        EXPECT_EQ(ipv4->GetAddress(index, 0).GetLocal(), expectedAddress);
        EXPECT_EQ(ipv4->GetAddress(index, 0).GetMask(), Ipv4Mask("255.255.255.0"));
    };
    for (uint32_t i = 0; i < config.workers; ++i)
    {
        uint32_t leaf = config.mode == AccessMode::ServerGrouped ? i / config.gpusPerServer
                                                                 : i % config.gpusPerServer;
        expected.insert(edge(workers.Get(i), leaves.Get(leaf)));
        workerIds.insert(workers.Get(i)->GetId());
        ++accessCounts[leaf];
        ASSERT_EQ(workers.Get(i)->GetNDevices(), 2);
        Ptr<PointToPointNetDevice> device;
        for (uint32_t j = 0; j < workers.Get(i)->GetNDevices(); ++j)
        {
            if (auto accessDevice = DynamicCast<PointToPointNetDevice>(workers.Get(i)->GetDevice(j)))
            {
                ASSERT_FALSE(device) << "Each worker must have exactly one access device";
                device = accessDevice;
            }
        }
        ASSERT_TRUE(device);
        auto channel = device->GetChannel();
        ASSERT_TRUE(channel);
        ASSERT_EQ(channel->GetNDevices(), 2);
        auto peer = channel->GetDevice(0) == device ? channel->GetDevice(1) : channel->GetDevice(0);
        EXPECT_EQ(peer->GetNode(), leaves.Get(leaf));
        std::string subnet = "10.1." + std::to_string(i);
        EXPECT_EQ(layout.addresses[i], Ipv4Address((subnet + ".1").c_str()));
        address(device, Ipv4Address((subnet + ".1").c_str()));
        address(peer, Ipv4Address((subnet + ".2").c_str()));
    }
    for (uint32_t l = 0; l < config.leaves; ++l)
    {
        EXPECT_EQ(leaves.Get(l)->GetNDevices(), 1 + accessCounts[l] + config.spines);
        for (uint32_t s = 0; s < config.spines; ++s)
        {
            expected.insert(edge(leaves.Get(l), spines.Get(s)));
        }
    }
    for (uint32_t s = 0; s < config.spines; ++s)
    {
        EXPECT_EQ(spines.Get(s)->GetNDevices(), 1 + config.leaves);
    }
    std::set<const NetDevice*> uniqueDevices;
    std::set<const Channel*> channels;
    for (uint32_t i = 0; i < layout.devices.GetN(); ++i)
    {
        auto device = DynamicCast<PointToPointNetDevice>(layout.devices.Get(i));
        ASSERT_TRUE(device);
        EXPECT_TRUE(uniqueDevices.insert(PeekPointer(device)).second);
        EXPECT_EQ(device->GetMtu(), 1500);
        ASSERT_TRUE(device->GetQueue());
        EXPECT_EQ(device->GetQueue()->GetMaxSize(), QueueSize("65536p"));
        auto channel = DynamicCast<PointToPointChannel>(device->GetChannel());
        ASSERT_TRUE(channel);
        ASSERT_EQ(channel->GetNDevices(), 2);
        auto a = channel->GetDevice(0)->GetNode();
        auto b = channel->GetDevice(1)->GetNode();
        bool access = workerIds.contains(a->GetId()) || workerIds.contains(b->GetId());
        DataRateValue rate;
        device->GetAttribute("DataRate", rate);
        EXPECT_EQ(rate.Get(), DataRate(access ? config.bandwidth : config.fabricBandwidth));
        TimeValue delay;
        channel->GetAttribute("Delay", delay);
        EXPECT_EQ(delay.Get(), access ? config.delay : config.fabricDelay);
        if (channels.insert(PeekPointer(channel)).second)
        {
            EXPECT_TRUE(actual.insert(edge(a, b)).second);
            if (!access)
            {
                for (uint32_t l = 0; l < config.leaves; ++l)
                {
                    for (uint32_t s = 0; s < config.spines; ++s)
                    {
                        if (edge(a, b) == edge(leaves.Get(l), spines.Get(s)))
                        {
                            std::string subnet = "10.2." + std::to_string(l * config.spines + s);
                            auto leafDevice =
                                a == leaves.Get(l) ? channel->GetDevice(0) : channel->GetDevice(1);
                            auto spineDevice =
                                a == spines.Get(s) ? channel->GetDevice(0) : channel->GetDevice(1);
                            address(leafDevice, Ipv4Address((subnet + ".1").c_str()));
                            address(spineDevice, Ipv4Address((subnet + ".2").c_str()));
                        }
                    }
                }
            }
        }
    }
    for (uint32_t i = 0; i < layout.devices.GetN(); ++i)
    {
        auto channel = layout.devices.Get(i)->GetChannel();
        EXPECT_TRUE(uniqueDevices.contains(PeekPointer(channel->GetDevice(0))));
        EXPECT_TRUE(uniqueDevices.contains(PeekPointer(channel->GetDevice(1))));
    }
    EXPECT_EQ(actual, expected);
}

/** @param count Notification count. @param packet Unused traced packet. */
inline void
CountFabricTx(uint64_t* count, Ptr<const Packet> packet)
{
    (void)packet;
    ++*count;
}

/** @param bytes Receiver payload accumulator. @param socket Receiver endpoint. */
inline void
CountFabricRx(uint64_t* bytes, Ptr<Socket> socket)
{
    while (auto packet = socket->Recv())
    {
        *bytes += packet->GetSize();
    }
}

/** Check real forwarding using supplied socket and trace handling.
 * @param policy Topology implementation. @param config Fabric parameters.
 * @param src Source rank. @param dst Destination rank. */
inline void
CheckFabricPath(Policy& policy, const NetworkConfig& config, uint32_t src, uint32_t dst)
{
    NodeContainer workers, leaves, spines;
    workers.Create(config.workers);
    leaves.Create(config.leaves);
    spines.Create(config.spines);
    auto layout = policy.Topology(workers, leaves, spines, config);
    ASSERT_EQ(layout.addresses.size(), config.workers);
    uint64_t totalTx = 0;
    uint64_t spineTx = 0;
    for (uint32_t i = 0; i < layout.devices.GetN(); ++i)
    {
        auto device = layout.devices.Get(i);
        ASSERT_TRUE(
            device->TraceConnectWithoutContext("MacTx",
                                               MakeBoundCallback(&CountFabricTx, &totalTx)));
        for (uint32_t s = 0; s < config.spines; ++s)
        {
            if (device->GetNode() == spines.Get(s))
            {
                ASSERT_TRUE(device->TraceConnectWithoutContext(
                    "MacTx",
                    MakeBoundCallback(&CountFabricTx, &spineTx)));
            }
        }
    }
    auto sink = Socket::CreateSocket(workers.Get(dst), UdpSocketFactory::GetTypeId());
    ASSERT_EQ(sink->Bind(InetSocketAddress(Ipv4Address::GetAny(), 9021)), 0);
    uint64_t received = 0;
    sink->SetRecvCallback(MakeBoundCallback(&CountFabricRx, &received));
    auto source = Socket::CreateSocket(workers.Get(src), UdpSocketFactory::GetTypeId());
    Simulator::ScheduleNow([source, destination = layout.addresses.at(dst)] {
        EXPECT_EQ(source->SendTo(Create<Packet>(97), 0, InetSocketAddress(destination, 9021)), 97);
    });
    Simulator::Stop(MilliSeconds(20));
    Simulator::Run();
    EXPECT_EQ(received, 97);
    auto leaf = [&](uint32_t rank) {
        return config.mode == AccessMode::ServerGrouped ? rank / config.gpusPerServer
                                                        : rank % config.gpusPerServer;
    };
    bool local = leaf(src) == leaf(dst);
    EXPECT_EQ(totalTx, local ? 2 : 4);
    EXPECT_EQ(spineTx, local ? 0 : 1);
    source->Close();
    sink->Close();
}

/** @param counts Per-destination/source receive counts. @param dst Destination rank.
 * @param socket Ready teacher UDP receiver. */
inline void
CountFabricPairs(std::vector<std::vector<uint32_t>>* counts, uint32_t dst, Ptr<Socket> socket)
{
    Address from;
    while (auto packet = socket->RecvFrom(from))
    {
        ASSERT_EQ(packet->GetSize(), 1);
        uint8_t src;
        packet->CopyData(&src, 1);
        ASSERT_LT(src, counts->size());
        std::string ip = "10.1." + std::to_string(src) + ".1";
        EXPECT_EQ(InetSocketAddress::ConvertFrom(from).GetIpv4(), Ipv4Address(ip.c_str()));
        ++counts->at(dst).at(src);
    }
}

/** @param policy Topology implementation. @param config Fabric parameters. */
inline void
CheckFabricAllPairs(Policy& policy, const NetworkConfig& config)
{
    NodeContainer workers, leaves, spines;
    workers.Create(config.workers);
    leaves.Create(config.leaves);
    spines.Create(config.spines);
    auto layout = policy.Topology(workers, leaves, spines, config);
    ASSERT_EQ(layout.addresses.size(), config.workers);
    std::vector<std::vector<uint32_t>> counts(config.workers,
                                              std::vector<uint32_t>(config.workers));
    std::vector<Ptr<Socket>> sinks, sources;
    for (uint32_t i = 0; i < config.workers; ++i)
    {
        auto sink = Socket::CreateSocket(workers.Get(i), UdpSocketFactory::GetTypeId());
        ASSERT_EQ(sink->Bind(InetSocketAddress(Ipv4Address::GetAny(), 9022)), 0);
        sink->SetRecvCallback(MakeBoundCallback(&CountFabricPairs, &counts, i));
        sinks.push_back(sink);
        sources.push_back(Socket::CreateSocket(workers.Get(i), UdpSocketFactory::GetTypeId()));
    }
    Simulator::ScheduleNow([&] {
        for (uint32_t src = 0; src < config.workers; ++src)
        {
            uint8_t payload = src;
            for (uint32_t dst = 0; dst < config.workers; ++dst)
            {
                if (src != dst)
                {
                    EXPECT_EQ(
                        sources[src]->SendTo(Create<Packet>(&payload, 1),
                                             0,
                                             InetSocketAddress(layout.addresses.at(dst), 9022)),
                        1);
                }
            }
        }
    });
    Simulator::Stop(MilliSeconds(20));
    Simulator::Run();
    for (uint32_t dst = 0; dst < config.workers; ++dst)
    {
        for (uint32_t src = 0; src < config.workers; ++src)
        {
            EXPECT_EQ(counts[dst][src], src == dst ? 0 : 1);
        }
        sinks[dst]->Close();
        sources[dst]->Close();
    }
}

/** @param sample Recorded sample. @param id Message ID. @param message Expected transfer.
 * @param start Enqueue time. @param finish Last payload receive time. */
inline void
CheckMessageSample(const MessageSample& sample,
                   uint64_t id,
                   Transfer message,
                   Time start,
                   Time finish)
{
    EXPECT_EQ(sample.id, id);
    EXPECT_EQ(sample.message, message);
    EXPECT_EQ(sample.start, start);
    EXPECT_EQ(sample.finish, finish);
    EXPECT_EQ(sample.fct, finish - start);
    ASSERT_GT(finish, start);
    double expected = static_cast<double>(message.bytes) * 8.0 / (finish - start).GetSeconds();
    EXPECT_TRUE(std::isfinite(sample.goodputBps));
    EXPECT_NEAR(sample.goodputBps, expected, std::max(1e-6, expected * 1e-9));
}

/** @param network Executed UDP network with an independent delivery log. */
inline void
CheckMessageStatistics(const UdpNetwork& network)
{
    const auto& actual = network.MessageStatistics();
    const auto& delivered = network.Deliveries();
    EXPECT_TRUE(actual.pending.empty());
    EXPECT_EQ(actual.messages, delivered.size());
    ASSERT_EQ(actual.samples.size(), delivered.size());
    uint64_t bytes = 0;
    for (size_t i = 0; i < delivered.size(); ++i)
    {
        const auto& delivery = delivered[i];
        bytes += delivery.message.bytes;
        CheckMessageSample(actual.samples[i],
                           delivery.id,
                           delivery.message,
                           delivery.sent,
                           delivery.received);
    }
    EXPECT_EQ(actual.bytes, bytes);
    EXPECT_EQ(actual.bytes, network.ReceivedBytes());
}

/** @param policy Group generator. @param mesh Valid mesh dimensions. */
inline void
CheckGroups(Policy& policy, const Mesh& mesh)
{
    auto groups = policy.Groups(mesh);
    using Buckets = std::map<std::array<uint32_t, 4>, Group>;
    Buckets tensor, context, pipeline, expert, gradient;
    uint32_t world = mesh.data * mesh.pipeline * mesh.context * mesh.tensor;
    for (uint32_t rank = 0; rank < world; ++rank)
    {
        uint32_t t = rank % mesh.tensor;
        uint32_t c = (rank / mesh.tensor) % mesh.context;
        uint32_t p = (rank / (mesh.tensor * mesh.context)) % mesh.pipeline;
        uint32_t d = rank / (mesh.tensor * mesh.context * mesh.pipeline);
        tensor[{d, p, c, 0}].push_back(rank);
        context[{d, p, t, 0}].push_back(rank);
        pipeline[{d, c, t, 0}].push_back(rank);
        expert[{p, c, t, d / mesh.expert}].push_back(rank);
        gradient[{p, t, 0, 0}].push_back(rank);
    }
    auto compare = [](std::vector<Group> actual, const Buckets& buckets) {
        std::vector<Group> expected;
        for (const auto& [key, group] : buckets)
        {
            (void)key;
            expected.push_back(group);
        }
        std::sort(actual.begin(), actual.end());
        std::sort(expected.begin(), expected.end());
        EXPECT_EQ(actual, expected);
    };
    compare(groups.tensor, tensor);
    compare(groups.context, context);
    compare(groups.pipeline, pipeline);
    compare(groups.expert, expert);
    compare(groups.gradient, gradient);
}

/** @param policy Exchange planner. @param group Ranks. @param matrix Byte counts. */
inline void
CheckAllToAll(Policy& policy, const Group& group, const Matrix& matrix)
{
    uint32_t n = group.size();
    for (uint32_t step = 0; step + 1 < n; ++step)
    {
        auto round = policy.AllToAll(group, matrix, step);
        ASSERT_EQ(round.size(), n);
        for (uint32_t i = 0; i < n; ++i)
        {
            uint32_t j = (i + step + 1) % n;
            Transfer expected{group[i], group[j], matrix[i][j], 0};
            EXPECT_EQ(std::count(round.begin(), round.end(), expected), 1);
        }
    }
}

/**
 * @ingroup tests
 * Fixture that resets global ns-3 state even after exceptions or fatal assertions.
 */
class LabTest : public ::testing::Test
{
  protected:
    void TearDown() override
    {
        Simulator::Destroy();
    }
};

/** @param graph Task graph. @param label Unique label. @return Matching task ID. */
inline TaskId
Find(const Graph& graph, const std::string& label)
{
    for (TaskId i = 0; i < graph.Tasks().size(); ++i)
    {
        if (graph.Tasks()[i].label == label)
        {
            return i;
        }
    }
    throw std::runtime_error("Missing task: " + label);
}

/** @param graph Task graph. @param before Predecessor. @param after Successor.
 * @return Whether a strict dependency path exists. */
inline bool
Ancestor(const Graph& graph, TaskId before, TaskId after)
{
    std::set<TaskId> seen;
    Deps pending = graph.Tasks().at(after).deps;
    while (!pending.empty())
    {
        auto id = pending.back();
        pending.pop_back();
        if (id == before)
        {
            return true;
        }
        if (seen.insert(id).second)
        {
            const auto& deps = graph.Tasks().at(id).deps;
            pending.insert(pending.end(), deps.begin(), deps.end());
        }
    }
    return false;
}

using RequiredEdges = std::vector<std::pair<TaskId, TaskId>>; ///< Semantic ordering requirements.

/** @param graph Graph to inspect. @param before Required predecessor.
 * @param after Required successor. @param edges Runtime checks to perform after execution. */
inline void
RequireDependency(const Graph& graph, TaskId before, TaskId after, RequiredEdges& edges)
{
    EXPECT_TRUE(Ancestor(graph, before, after))
        << graph.Tasks().at(after).label << " must depend on " << graph.Tasks().at(before).label;
    edges.emplace_back(before, after);
}

/** @param graph Executed graph. @param executor Execution records.
 * @param required Semantic dependencies to verify independently of the submitted deps. */
inline void
CheckExecution(const Graph& graph, const Executor& executor, const RequiredEdges& required = {})
{
    ASSERT_TRUE(executor.Complete());
    const auto& events = executor.Events();
    for (TaskId id = 0; id < graph.Tasks().size(); ++id)
    {
        const auto& task = graph.Tasks()[id];
        ASSERT_TRUE(events[id].started);
        for (auto dep : task.deps)
        {
            EXPECT_GE(events[id].start, events[dep].finish)
                << task.label << " starts before " << graph.Tasks()[dep].label << " finishes";
        }
        if (task.kind == Kind::Compute)
        {
            EXPECT_EQ(events[id].finish - events[id].start, executor.ComputeDuration(id));
            for (TaskId other = 0; other < id; ++other)
            {
                const auto& previous = graph.Tasks()[other];
                if (previous.kind == Kind::Compute && previous.group == task.group)
                {
                    EXPECT_TRUE(events[id].start >= events[other].finish ||
                                events[other].start >= events[id].finish);
                }
            }
        }
    }
    for (const auto& [before, after] : required)
    {
        EXPECT_GE(events.at(after).start, events.at(before).finish)
            << graph.Tasks().at(after).label << " starts before required predecessor "
            << graph.Tasks().at(before).label << " finishes";
    }
}

/** @param graph Graph to seed. @param withInitialDeps Whether to add predecessors.
 * @return Two independent predecessor tasks, or an empty dependency list. */
inline Deps
AddInitialComputes(Graph& graph, bool withInitialDeps)
{
    if (!withInitialDeps)
    {
        return {};
    }
    return {graph.Compute(30, MicroSeconds(13), {}, "initial-first"),
            graph.Compute(31, MicroSeconds(29), {}, "initial-second")};
}

/** Verify complete DP/TP graphs using the fixed-delay backend.
 * @param policy Strategy. @param dp Select DP instead of TP. @param group Ranks.
 * @param count Iterations/layers. @param bytes Full tensor bytes.
 * @param duration Base duration of a worker's compute task.
 * @param scales Fixed worker compute multipliers.
 * @param withInitialDeps Whether to supply initial predecessors. */
inline void
CheckRepeated(Policy& policy, bool dp, Group group, uint32_t count, uint64_t bytes,
              Time duration = MicroSeconds(11), Executor::ComputeScales scales = {},
              bool withInitialDeps = true)
{
    Graph graph;
    RequiredEdges required;
    auto predecessors = AddInitialComputes(graph, withInitialDeps);
    auto end = dp ? policy.Dp(graph, group, count, duration, bytes, predecessors)
                  : policy.Tp(graph, group, count, duration, bytes, predecessors);
    ASSERT_EQ(graph.Tasks().size(), predecessors.size() + count * (group.size() + 1));
    std::string prefix = dp ? "dp" : "tp";
    for (uint32_t i = 0; i < count; ++i)
    {
        auto sync = Find(graph, prefix + ".sync." + std::to_string(i));
        const auto& task = graph.Tasks()[sync];
        EXPECT_EQ(task.kind, Kind::AllReduce);
        EXPECT_EQ(task.group, group);
        EXPECT_EQ(task.bytes, bytes);
        for (auto rank : group)
        {
            auto compute =
                Find(graph, prefix + ".compute." + std::to_string(i) + "." + std::to_string(rank));
            EXPECT_EQ(graph.Tasks()[compute].kind, Kind::Compute);
            EXPECT_EQ(graph.Tasks()[compute].group, Group{rank});
            EXPECT_EQ(graph.Tasks()[compute].duration, duration);
            RequireDependency(graph, compute, sync, required);
            for (auto predecessor : predecessors)
            {
                RequireDependency(graph, predecessor, compute, required);
            }
        }
        predecessors = {sync};
    }
    EXPECT_EQ(end, Find(graph, prefix + ".sync." + std::to_string(count - 1)));
    Executor executor(graph, policy, nullptr, scales);
    executor.Run();
    CheckExecution(graph, executor, required);
}

/** @param policy Strategy. @param stages Ordered ranks. @param count Microbatches.
 * @param duration Base duration of each forward or backward stage task.
 * @param scales Fixed worker compute multipliers.
 * @param withInitialDeps Whether to supply initial predecessors. */
inline void
CheckPipeline(Policy& policy, Group stages, uint32_t count, Time duration = MicroSeconds(9),
              Executor::ComputeScales scales = {}, bool withInitialDeps = true)
{
    Graph graph;
    RequiredEdges required;
    const auto initial = AddInitialComputes(graph, withInitialDeps);
    auto ends = policy.Pp(graph, stages, count, duration, 2053, initial);
    uint32_t n = stages.size();
    ASSERT_EQ(graph.Tasks().size(), initial.size() + 2 * count * n + 2 * count * (n - 1));
    ASSERT_EQ(ends.size(), count);
    for (uint32_t m = 0; m < count; ++m)
    {
        auto last = Find(graph, "pp.b." + std::to_string(m) + ".0");
        EXPECT_NE(std::find(ends.begin(), ends.end(), last), ends.end());
        for (uint32_t s = 0; s < n; ++s)
        {
            std::string suffix = std::to_string(m) + "." + std::to_string(s);
            auto f = Find(graph, "pp.f." + suffix);
            auto b = Find(graph, "pp.b." + suffix);
            EXPECT_EQ(graph.Tasks()[f].kind, Kind::Compute);
            EXPECT_EQ(graph.Tasks()[b].kind, Kind::Compute);
            EXPECT_EQ(graph.Tasks()[f].group, Group{stages[s]});
            EXPECT_EQ(graph.Tasks()[b].group, Group{stages[s]});
            EXPECT_EQ(graph.Tasks()[f].duration, duration);
            EXPECT_EQ(graph.Tasks()[b].duration, duration);
            for (auto predecessor : initial)
            {
                RequireDependency(graph, predecessor, f, required);
            }
            for (uint32_t other = 0; other < count; ++other)
            {
                RequireDependency(graph,
                                  Find(graph, "pp.f." + std::to_string(other) + "." + std::to_string(n - 1)),
                                  b,
                                  required);
            }
            if (m > 0)
            {
                RequireDependency(graph,
                                  Find(graph, "pp.f." + std::to_string(m - 1) + "." + std::to_string(s)),
                                  f,
                                  required);
            }
            if (m + 1 < count)
            {
                RequireDependency(graph,
                                  Find(graph, "pp.b." + std::to_string(m + 1) + "." + std::to_string(s)),
                                  b,
                                  required);
            }
            if (s + 1 < n)
            {
                auto send = Find(graph, "pp.f.send." + suffix);
                EXPECT_EQ(graph.Tasks()[send].kind, Kind::Send);
                const auto& transfer = graph.Tasks()[send].transfer;
                EXPECT_EQ(transfer.src, stages[s]);
                EXPECT_EQ(transfer.dst, stages[s + 1]);
                EXPECT_EQ(transfer.bytes, 2053);
                RequireDependency(graph, f, send, required);
                RequireDependency(graph,
                                  send,
                                  Find(graph, "pp.f." + std::to_string(m) + "." + std::to_string(s + 1)),
                                  required);
            }
            if (s > 0)
            {
                auto send = Find(graph, "pp.b.send." + suffix);
                EXPECT_EQ(graph.Tasks()[send].kind, Kind::Send);
                const auto& transfer = graph.Tasks()[send].transfer;
                EXPECT_EQ(transfer.src, stages[s]);
                EXPECT_EQ(transfer.dst, stages[s - 1]);
                EXPECT_EQ(transfer.bytes, 2053);
                RequireDependency(graph, b, send, required);
                RequireDependency(graph,
                                  send,
                                  Find(graph, "pp.b." + std::to_string(m) + "." + std::to_string(s - 1)),
                                  required);
            }
        }
    }
    Executor executor(graph, policy, nullptr, scales);
    executor.Run();
    CheckExecution(graph, executor, required);
}

/** @param policy Strategy. @param group Ordered ranks. @param tokens Routing counts.
 * @param perToken Base compute duration for each token delivered to an expert.
 * @param scales Fixed worker compute multipliers.
 * @param withInitialDeps Whether to supply initial predecessors. */
inline void
CheckExperts(Policy& policy, Group group, Matrix tokens, Time perToken = MicroSeconds(2),
             Executor::ComputeScales scales = {}, bool withInitialDeps = true)
{
    Graph graph;
    RequiredEdges required;
    const auto initial = AddInitialComputes(graph, withInitialDeps);
    auto end = policy.Ep(graph, group, tokens, 257, perToken, initial);
    ASSERT_EQ(graph.Tasks().size(), initial.size() + group.size() + 2);
    auto dispatch = Find(graph, "ep.dispatch");
    auto combine = Find(graph, "ep.combine");
    EXPECT_EQ(end, combine);
    ASSERT_EQ(graph.Tasks()[dispatch].kind, Kind::AllToAllV);
    ASSERT_EQ(graph.Tasks()[combine].kind, Kind::AllToAllV);
    EXPECT_EQ(graph.Tasks()[dispatch].group, group);
    EXPECT_EQ(graph.Tasks()[combine].group, group);
    for (auto predecessor : initial)
    {
        RequireDependency(graph, predecessor, dispatch, required);
    }
    ASSERT_EQ(graph.Tasks()[dispatch].matrix.size(), group.size());
    ASSERT_EQ(graph.Tasks()[combine].matrix.size(), group.size());
    for (uint32_t j = 0; j < group.size(); ++j)
    {
        auto compute = Find(graph, "ep.compute." + std::to_string(j));
        uint64_t count = 0;
        for (uint32_t i = 0; i < group.size(); ++i)
        {
            ASSERT_EQ(graph.Tasks()[dispatch].matrix[i].size(), group.size());
            ASSERT_EQ(graph.Tasks()[combine].matrix[j].size(), group.size());
            EXPECT_EQ(graph.Tasks()[dispatch].matrix[i][j], tokens[i][j] * 257);
            EXPECT_EQ(graph.Tasks()[combine].matrix[j][i], tokens[i][j] * 257);
            count += tokens[i][j];
        }
        EXPECT_EQ(graph.Tasks()[compute].kind, Kind::Compute);
        EXPECT_EQ(graph.Tasks()[compute].group, Group{group[j]});
        EXPECT_EQ(graph.Tasks()[compute].duration, perToken * count);
        RequireDependency(graph, dispatch, compute, required);
        RequireDependency(graph, compute, combine, required);
    }
    Executor executor(graph, policy, nullptr, scales);
    executor.Run();
    CheckExecution(graph, executor, required);
}

/** @param policy Strategy. @param group Ordered CP ranks. @param bytes Full K+V bytes.
 * @param duration Base duration of attention on two nonempty blocks.
 * @param scales Fixed worker compute multipliers.
 * @param withInitialDeps Whether to supply initial predecessors. */
inline void
CheckContext(Policy& policy, Group group, uint64_t bytes, Time duration = MicroSeconds(3),
             Executor::ComputeScales scales = {}, bool withInitialDeps = true)
{
    Graph graph;
    RequiredEdges required;
    const auto initial = AddInitialComputes(graph, withInitialDeps);
    auto ends = policy.Cp(graph, group, bytes, duration, initial);
    uint32_t n = group.size();
    auto shards = Split(bytes, n);
    ASSERT_EQ(graph.Tasks().size(), initial.size() + n * n + n * (n - 1));
    ASSERT_EQ(ends.size(), n);
    EXPECT_EQ(std::set<TaskId>(ends.begin(), ends.end()).size(), n);
    for (uint32_t i = 0; i < n; ++i)
    {
        std::set<uint32_t> visited;
        for (uint32_t step = 0; step < n; ++step)
        {
            uint32_t owner = (i + n - step) % n;
            visited.insert(owner);
            auto suffix = std::to_string(step) + "." + std::to_string(i);
            auto compute = Find(graph, "cp.attn." + suffix);
            const auto& task = graph.Tasks()[compute];
            EXPECT_EQ(task.kind, Kind::Compute);
            EXPECT_EQ(task.group, Group{group[i]});
            EXPECT_EQ(task.duration, (shards[i] == 0 || shards[owner] == 0) ? Seconds(0) : duration);
            for (auto predecessor : initial)
            {
                RequireDependency(graph, predecessor, compute, required);
            }
            if (step > 0)
            {
                auto previous = std::to_string(step - 1) + ".";
                RequireDependency(graph,
                                  Find(graph, "cp.attn." + previous + std::to_string(i)),
                                  compute,
                                  required);
                RequireDependency(graph,
                                  Find(graph, "cp.kv." + previous + std::to_string((i + n - 1) % n)),
                                  compute,
                                  required);
            }
            if (step + 1 < n)
            {
                auto send = Find(graph, "cp.kv." + suffix);
                EXPECT_EQ(graph.Tasks()[send].kind, Kind::Send);
                EXPECT_EQ(graph.Tasks()[send].transfer,
                          (Transfer{group[i], group[(i + 1) % n], shards[owner], owner}));
                RequireDependency(graph, compute, send, required);
            }
            else
            {
                EXPECT_NE(std::find(ends.begin(), ends.end(), compute), ends.end());
            }
        }
        EXPECT_EQ(visited.size(), n);
    }
    Executor executor(graph, policy, nullptr, scales);
    executor.Run();
    CheckExecution(graph, executor, required);
}

/** @param policy Ring implementation. @param group Ordered ranks. @param bytes Tensor size.
 * @param gather Select AllGather. */
inline void
CheckRing(Policy& policy, Group group, uint64_t bytes, bool gather)
{
    uint32_t n = group.size();
    auto sizes = Split(bytes, n);
    for (uint32_t step = 0; step + 1 < n; ++step)
    {
        auto round = gather ? policy.AllGather(group, bytes, step)
                            : policy.ReduceScatter(group, bytes, step);
        ASSERT_EQ(round.size(), n);
        for (uint32_t i = 0; i < n; ++i)
        {
            uint32_t shard = (i + n + (gather ? 1 : 0) - step) % n;
            Transfer expected{group[i], group[(i + 1) % n], sizes[shard], shard};
            // Message vector order is not part of the public contract.
            EXPECT_EQ(std::count(round.begin(), round.end(), expected), 1);
        }
    }
}
} // namespace ns3::llmlab
#endif
