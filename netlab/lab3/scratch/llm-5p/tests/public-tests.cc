/* SPDX-License-Identifier: GPL-2.0-only */
#include "support.h"

namespace ns3::llmlab
{
/** @param count Payload accumulator. @param socket Receiver. */
void
CountReceived(uint32_t* count, Ptr<Socket> socket)
{
    while (auto packet = socket->Recv())
    {
        *count += packet->GetSize();
    }
}

/** @param events Captured IDs and transfers. @param id Message ID.
 * @param message Trace payload. */
void
CaptureMessage(std::vector<std::pair<uint64_t, Transfer>>* events, uint64_t id, Transfer message)
{
    events->emplace_back(id, message);
}

/** @ingroup tests
 * Server-grouped leaf-spine checkpoint. */
class CP01 : public LabTest
{
};

/** @ingroup tests
 * Rail-optimized leaf-spine checkpoint. */
class CP02 : public LabTest
{
};

/** @ingroup tests
 * UDP endpoint checkpoint. */
class CP03 : public LabTest
{
};

/** @ingroup tests
 * Message trace connection checkpoint. */
class CP04 : public LabTest
{
};

/** @ingroup tests
 * Message FCT and payload goodput checkpoint. */
class CP05 : public LabTest
{
};

/** @ingroup tests
 * Packetization checkpoint. */
class CP06 : public LabTest
{
};

/** @ingroup tests
 * Receive accounting checkpoint. */
class CP07 : public LabTest
{
};

/** @ingroup tests
 * ReduceScatter checkpoint. */
class CP08 : public LabTest
{
};

/** @ingroup tests
 * AllGather checkpoint. */
class CP09 : public LabTest
{
};

/** @ingroup tests
 * Data parallelism checkpoint. */
class CP10 : public LabTest
{
};

/** @ingroup tests
 * Tensor parallelism checkpoint. */
class CP11 : public LabTest
{
};

/** @ingroup tests
 * Pipeline parallelism checkpoint. */
class CP12 : public LabTest
{
};

/** @ingroup tests
 * AllToAllV planning checkpoint. */
class CP13 : public LabTest
{
};

/** @ingroup tests
 * Expert parallelism checkpoint. */
class CP14 : public LabTest
{
};

/** @ingroup tests
 * Context parallelism checkpoint. */
class CP15 : public LabTest
{
};

/** @ingroup tests
 * Parallel communicators checkpoint. */
class CP16 : public LabTest
{
};

/** @ingroup tests
 * Boundary cases for the published input ranges. */
class CP17 : public LabTest
{
};

TEST_F(CP01, ServerGroupedLeafSpine)
{
    auto policy = MakePolicy();
    NetworkConfig config{16, "800Mbps", MicroSeconds(17)};
    config.fabricBandwidth = "1600Mbps";
    config.fabricDelay = MicroSeconds(3);
    CheckFabric(*policy, config);
}

TEST_F(CP02, RailOptimizedLeafSpine)
{
    auto policy = MakePolicy();
    NetworkConfig config{16, "800Mbps", MicroSeconds(17)};
    config.mode = AccessMode::RailOptimized;
    config.fabricBandwidth = "1600Mbps";
    config.fabricDelay = MicroSeconds(3);
    CheckFabric(*policy, config);
}

TEST_F(CP01, LocalAndCrossLeafForwarding)
{
    auto policy = MakePolicy();
    NetworkConfig config{16};
    config.mode = AccessMode::ServerGrouped;
    for (auto dst : {1u, 4u})
    {
        CheckFabricPath(*policy, config, 0, dst);
        Simulator::Destroy();
    }
}

TEST_F(CP01, AllWorkerPairsReachable)
{
    auto policy = MakePolicy();
    NetworkConfig config{16};
    config.mode = AccessMode::ServerGrouped;
    CheckFabricAllPairs(*policy, config);
}

TEST_F(CP02, CrossServerSameAndCrossRailForwarding)
{
    auto policy = MakePolicy();
    NetworkConfig config{16};
    config.mode = AccessMode::RailOptimized;
    for (auto dst : {4u, 5u})
    {
        CheckFabricPath(*policy, config, 0, dst);
        Simulator::Destroy();
    }
}

TEST_F(CP02, AllWorkerPairsReachable)
{
    auto policy = MakePolicy();
    NetworkConfig config{16};
    config.mode = AccessMode::RailOptimized;
    CheckFabricAllPairs(*policy, config);
}

TEST_F(CP03, UdpEndpointAndReceiveCallback)
{
    auto checkEndpoint = [](Ptr<Socket> socket, uint16_t port) {
        Address local;
        ASSERT_EQ(socket->GetSockName(local), 0);
        ASSERT_TRUE(InetSocketAddress::IsMatchingType(local));
        EXPECT_EQ(InetSocketAddress::ConvertFrom(local).GetPort(), port);
        EXPECT_EQ(InetSocketAddress::ConvertFrom(local).GetIpv4(), Ipv4Address::GetAny());
        UintegerValue buffer;
        socket->GetAttribute("RcvBufSize", buffer);
        EXPECT_EQ(buffer.Get(), 16 * 1024 * 1024);
    };
    auto policy = MakePolicy();
    NodeContainer nodes;
    nodes.Create(1);
    InternetStackHelper stack;
    stack.SetIpv6StackInstall(false);
    stack.Install(nodes);
    uint32_t received = 0;
    auto sink =
        policy->OpenSocket(nodes.Get(0), 9017, MakeBoundCallback(&CountReceived, &received));
    ASSERT_TRUE(sink);
    ASSERT_NO_FATAL_FAILURE(checkEndpoint(sink, 9017));
    auto source = policy->OpenSocket(nodes.Get(0), 9018, MakeNullCallback<void, Ptr<Socket>>());
    ASSERT_TRUE(source);
    ASSERT_NO_FATAL_FAILURE(checkEndpoint(source, 9018));
    Simulator::ScheduleNow([source] {
        EXPECT_EQ(source->SendTo(Create<Packet>(73),
                                 0,
                                 InetSocketAddress(Ipv4Address::GetLoopback(), 9017)),
                  73);
    });
    Simulator::Stop(MilliSeconds(1));
    Simulator::Run();
    EXPECT_EQ(received, 73);
    source->Close();
    sink->Close();
}

TEST_F(CP04, MessageStartAndCompleteConnections)
{
    auto policy = MakePolicy();
    auto source = CreateObject<MessageTrace>();
    auto other = CreateObject<MessageTrace>();
    using Events = std::vector<std::pair<uint64_t, Transfer>>;
    Events starts, completes, otherStarts, otherCompletes;
    ASSERT_TRUE(policy->AttachMessageTrace(source,
                                          MakeBoundCallback(&CaptureMessage, &starts),
                                          MakeBoundCallback(&CaptureMessage, &completes)));
    ASSERT_TRUE(policy->AttachMessageTrace(other,
                                          MakeBoundCallback(&CaptureMessage, &otherStarts),
                                          MakeBoundCallback(&CaptureMessage, &otherCompletes)));
    Transfer first{2, 0, 4097, 3};
    Transfer second{0, 1, 1031, 0};
    source->Start(7, first);
    other->Start(7, second);
    EXPECT_EQ(starts, (Events{{7, first}}));
    EXPECT_EQ(otherStarts, (Events{{7, second}}));
    EXPECT_TRUE(completes.empty());
    EXPECT_TRUE(otherCompletes.empty());
    Simulator::Schedule(MicroSeconds(5), [&] {
        other->Complete(7, second);
        EXPECT_TRUE(completes.empty());
        EXPECT_EQ(otherCompletes, (Events{{7, second}}));
    });
    Simulator::Schedule(MicroSeconds(13), [=] { source->Complete(7, first); });
    Simulator::Run();
    EXPECT_EQ(starts, (Events{{7, first}}));
    EXPECT_EQ(completes, (Events{{7, first}}));
    EXPECT_EQ(otherStarts, (Events{{7, second}}));
    EXPECT_EQ(otherCompletes, (Events{{7, second}}));
}

TEST_F(CP05, OverlappingMessagesAndPayloadGoodput)
{
    auto policy = MakePolicy();
    MessageStats stats;
    EXPECT_EQ(stats.messages, 0);
    EXPECT_EQ(stats.bytes, 0);
    EXPECT_TRUE(stats.pending.empty());
    EXPECT_TRUE(stats.samples.empty());
    Transfer large{0, 1, 65536, 2};
    Transfer small{2, 3, 1000, 0};
    Simulator::Schedule(MicroSeconds(7), [&] {
        policy->RecordMessage(stats, 11, large, false);
        EXPECT_EQ(stats.pending.at(11), Simulator::Now());
        EXPECT_EQ(stats.messages, 0);
        EXPECT_EQ(stats.bytes, 0);
        EXPECT_TRUE(stats.samples.empty());
    });
    Simulator::Schedule(MicroSeconds(9), [&] { policy->RecordMessage(stats, 12, small, false); });
    Simulator::Schedule(NanoSeconds(9500), [&] {
        policy->RecordMessage(stats, 12, small, true);
        EXPECT_EQ(stats.messages, 1);
        EXPECT_EQ(stats.bytes, 1000);
        EXPECT_EQ(stats.pending.size(), 1);
        EXPECT_TRUE(stats.pending.contains(11));
        EXPECT_FALSE(stats.pending.contains(12));
    });
    Simulator::Schedule(MicroSeconds(1007), [&] { policy->RecordMessage(stats, 11, large, true); });
    Simulator::Run();
    EXPECT_EQ(stats.messages, 2);
    EXPECT_EQ(stats.bytes, 66536);
    EXPECT_TRUE(stats.pending.empty());
    ASSERT_EQ(stats.samples.size(), 2);
    CheckMessageSample(stats.samples[0], 12, small, MicroSeconds(9), NanoSeconds(9500));
    CheckMessageSample(stats.samples[1], 11, large, MicroSeconds(7), MicroSeconds(1007));
}

TEST_F(CP06, PacketPayloadPlan)
{
    auto policy = MakePolicy();
    EXPECT_TRUE(policy->Packetize(0, 1024).empty());
    EXPECT_EQ(policy->Packetize(1, 1024), (std::vector<uint32_t>{1}));
    EXPECT_EQ(policy->Packetize(2048, 1024), (std::vector<uint32_t>{1024, 1024}));
    EXPECT_EQ(policy->Packetize(2053, 1024), (std::vector<uint32_t>{1024, 1024, 5}));
    EXPECT_EQ(policy->Packetize(2053, 1000), (std::vector<uint32_t>{1000, 1000, 53}));
    EXPECT_EQ(policy->Packetize(3, 1), (std::vector<uint32_t>{1, 1, 1}));
    constexpr uint32_t MAX_PAYLOAD = 1024;
    constexpr uint64_t MAX_MESSAGE = 1024 * 1024;
    EXPECT_EQ(policy->Packetize(MAX_MESSAGE, MAX_PAYLOAD),
              std::vector<uint32_t>(MAX_MESSAGE / MAX_PAYLOAD, MAX_PAYLOAD));
}

TEST_F(CP07, PartialOutOfOrderAndDuplicate)
{
    auto policy = MakePolicy();
    ReceiveState state;
    auto checkState = [&state](const std::set<uint32_t>& seen, uint64_t bytes, bool complete) {
        EXPECT_EQ(state.seen, seen);
        EXPECT_EQ(state.bytes, bytes);
        EXPECT_EQ(state.complete, complete);
    };
    EXPECT_FALSE(policy->Receive(state, 2, 17, 2065));
    checkState({2}, 17, false);
    EXPECT_FALSE(policy->Receive(state, 0, 1024, 2065));
    checkState({0, 2}, 1041, false);
    EXPECT_FALSE(policy->Receive(state, 0, 1024, 2065));
    checkState({0, 2}, 1041, false);
    EXPECT_TRUE(policy->Receive(state, 1, 1024, 2065));
    EXPECT_EQ(state.bytes, 2065);
    EXPECT_TRUE(state.complete);
    const auto completed = state;
    EXPECT_FALSE(policy->Receive(state, 1, 1024, 2065));
    checkState(completed.seen, completed.bytes, completed.complete);
}

TEST_F(CP07, IndependentMessages)
{
    auto policy = MakePolicy();
    ReceiveState first;
    ReceiveState second;
    EXPECT_FALSE(policy->Receive(first, 0, 1024, 1031));
    EXPECT_TRUE(policy->Receive(second, 0, 17, 17));
    EXPECT_TRUE(policy->Receive(first, 1, 7, 1031));
}

TEST_F(CP08, FourWorkerRing)
{
    auto policy = MakePolicy();
    CheckRing(*policy, {0, 1, 2, 3}, 8192, false);
}

TEST_F(CP09, AllGatherAfterReduceScatter)
{
    auto policy = MakePolicy();
    CheckRing(*policy, {0, 1, 2, 3}, 8192, true);
}

TEST_F(CP10, TwoIterations)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy, true, {0, 1, 2, 3}, 2, 8192);
}

TEST_F(CP11, ThreeLayers)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy, false, {0, 1}, 3, 4096);
}

TEST_F(CP10, WaitsForSlowWorker)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy, true, {0, 1, 2}, 2, 8192, NanoSeconds(5250), {{0, 3}, {1, 11}, {2, 5}});
}

TEST_F(CP11, WaitsForSlowWorker)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy, false, {0, 1, 2}, 2, 4096, NanoSeconds(7250), {{0, 5}, {1, 3}, {2, 11}});
}

TEST_F(CP12, UnevenStages)
{
    auto policy = MakePolicy();
    CheckPipeline(*policy, {0, 1, 2}, 3, NanoSeconds(4500), {{0, 1}, {1, 4}, {2, 2}});
}

TEST_F(CP15, UnevenAttentionWorkers)
{
    auto policy = MakePolicy();
    CheckContext(*policy, {0, 1, 2}, 4097, NanoSeconds(2750), {{0, 4}, {1, 1}, {2, 2}});
}

TEST_F(CP12, ThreeStageThreeMicrobatch)
{
    auto policy = MakePolicy();
    CheckPipeline(*policy, {0, 1, 2}, 3);
}

TEST_F(CP14, SkewedRoutingWithLocalTokens)
{
    auto policy = MakePolicy();
    CheckExperts(*policy, {0, 1, 2}, {{1, 3, 0}, {2, 0, 1}, {0, 4, 2}});
}

TEST_F(CP13, AllToAllRoundPlans)
{
    auto policy = MakePolicy();
    CheckAllToAll(*policy, {2, 0, 1}, {{100, 0, 17}, {3, 99, 5}, {7, 11, 9}});
}

TEST_F(CP15, RingKvAttention)
{
    auto policy = MakePolicy();
    CheckContext(*policy, {0, 1, 2}, 4097);
}

TEST_F(CP15, TwoRankKvExchange)
{
    auto policy = MakePolicy();
    CheckContext(*policy, {0, 1}, 4096);
}

TEST_F(CP10, EmptyInitialDependencies)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy,
                  true,
                  {3, 1, 7},
                  2,
                  8193,
                  MicroSeconds(11),
                  {},
                  /*withInitialDeps=*/false);
}

TEST_F(CP11, EmptyInitialDependencies)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy,
                  false,
                  {5, 2, 8},
                  2,
                  4097,
                  MicroSeconds(11),
                  {},
                  /*withInitialDeps=*/false);
}

TEST_F(CP12, EmptyInitialDependencies)
{
    auto policy = MakePolicy();
    CheckPipeline(*policy, {5, 2, 8}, 2, MicroSeconds(9), {}, /*withInitialDeps=*/false);
}

TEST_F(CP14, EmptyInitialDependencies)
{
    auto policy = MakePolicy();
    CheckExperts(*policy,
                 {3, 1},
                 {{2, 0}, {1, 4}},
                 NanoSeconds(1750),
                 {},
                 /*withInitialDeps=*/false);
}

TEST_F(CP15, EmptyInitialDependencies)
{
    auto policy = MakePolicy();
    CheckContext(*policy, {5, 2, 8}, 2053, MicroSeconds(3), {}, /*withInitialDeps=*/false);
}

TEST_F(CP16, FiveParallelCommunicators)
{
    auto policy = MakePolicy();
    CheckGroups(*policy, Mesh{});
}

TEST_F(CP17, UnevenAndSmallRingShards)
{
    auto policy = MakePolicy();
    for (uint64_t bytes : {0, 3, 1031, 16391})
    {
        CheckRing(*policy, {7, 2, 9, 1, 5}, bytes, false);
        CheckRing(*policy, {7, 2, 9, 1, 5}, bytes, true);
    }
}

TEST_F(CP17, LargestCollectiveGroup)
{
    auto policy = MakePolicy();
    const Group group{17, 3, 29, 11, 4, 31, 0, 10, 22, 2, 19, 7, 5, 13, 27, 8};
    CheckRing(*policy, group, 4099, false);
    CheckRing(*policy, group, 4099, true);

    const auto count = group.size();
    Matrix bytes(count, std::vector<uint64_t>(count));
    for (size_t src = 0; src < count; ++src)
    {
        for (size_t dst = 0; dst < count; ++dst)
        {
            bytes[src][dst] = (src + 2 * dst) % 5 == 0 ? 0 : src * count + dst + 1;
        }
    }
    CheckAllToAll(*policy, group, bytes);
}

TEST_F(CP17, SingleWorkerExperts)
{
    auto policy = MakePolicy();
    CheckExperts(*policy, {7}, {{3}});
}

TEST_F(CP17, DegenerateStrategies)
{
    auto policy = MakePolicy();
    CheckRepeated(*policy, true, {3}, 3, 0);
    Simulator::Destroy();
    CheckRepeated(*policy, false, {4}, 2, 1);
    Simulator::Destroy();
    CheckRepeated(*policy, false, {5, 1, 3}, 2, 0);
    Simulator::Destroy();
    CheckPipeline(*policy, {2}, 1);
    Simulator::Destroy();
    CheckContext(*policy, {7}, 0);
    Simulator::Destroy();
    CheckContext(*policy, {7}, 1031);
    Simulator::Destroy();
    CheckContext(*policy, {5, 1, 3, 0, 2}, 3);
    Simulator::Destroy();
    CheckContext(*policy, {2, 1, 0}, 0);
    Simulator::Destroy();
    CheckExperts(*policy, {2, 5, 1}, {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}});
    Simulator::Destroy();
    CheckExperts(*policy, {4, 1, 3}, {{0, 0, 9}, {0, 0, 1}, {0, 0, 2}});
}

TEST_F(CP17, PacketTailsAndSparseExchange)
{
    auto policy = MakePolicy();
    for (uint64_t bytes : {0, 1, 1023, 1024, 1025, 65539})
    {
        for (uint32_t limit : {31, 513, 1024})
        {
            auto packets = policy->Packetize(bytes, limit);
            ASSERT_EQ(packets.size(), (bytes + limit - 1) / limit);
            EXPECT_EQ(std::accumulate(packets.begin(), packets.end(), uint64_t{0}), bytes);
            for (size_t i = 0; i < packets.size(); ++i)
            {
                EXPECT_GT(packets[i], 0);
                EXPECT_LE(packets[i], limit);
                if (i + 1 < packets.size())
                {
                    EXPECT_EQ(packets[i], limit);
                }
            }
        }
    }
    CheckAllToAll(*policy,
                  {5, 1, 3, 0},
                  {{9, 0, 0, 1031}, {0, 0, 7, 0}, {3, 0, 0, 0}, {0, 11, 0, 2}});
}

TEST_F(CP17, InterleavedMessageMetricsAndSeparateInstances)
{
    auto policy = MakePolicy();
    MessageStats first, second;
    Transfer a{5, 1, 1, 2};
    Transfer b{1, 3, 1031, 7};
    Transfer c{0, 2, 1048576, 0};
    policy->RecordMessage(first, 1, a, false);
    policy->RecordMessage(second, 1, b, false);
    policy->RecordMessage(first, 2, c, false);
    Simulator::Schedule(NanoSeconds(17), [&] { policy->RecordMessage(second, 1, b, true); });
    Simulator::Schedule(NanoSeconds(19), [&] { policy->RecordMessage(first, 2, c, true); });
    Simulator::Schedule(NanoSeconds(23), [&] { policy->RecordMessage(first, 1, a, true); });
    Simulator::Run();
    EXPECT_TRUE(first.pending.empty());
    EXPECT_TRUE(second.pending.empty());
    EXPECT_EQ(first.messages, 2);
    EXPECT_EQ(first.bytes, 1048577);
    EXPECT_EQ(second.messages, 1);
    EXPECT_EQ(second.bytes, 1031);
    ASSERT_EQ(first.samples.size(), 2);
    ASSERT_EQ(second.samples.size(), 1);
    CheckMessageSample(first.samples[0], 2, c, Seconds(0), NanoSeconds(19));
    CheckMessageSample(first.samples[1], 1, a, Seconds(0), NanoSeconds(23));
    CheckMessageSample(second.samples[0], 1, b, Seconds(0), NanoSeconds(17));
}

TEST_F(CP17, SmallMeshShapes)
{
    auto policy = MakePolicy();
    CheckGroups(*policy, Mesh{1, 1, 1, 1, 1});
    CheckGroups(*policy, Mesh{2, 1, 1, 1, 1});
}

TEST_F(CP17, MaxRankMeshShapes)
{
    auto policy = MakePolicy();
    for (const auto& mesh : {Mesh{16, 1, 2, 1, 2},
                            Mesh{32, 1, 1, 1, 32},
                            Mesh{1, 32, 1, 1, 1},
                            Mesh{1, 1, 32, 1, 1},
                            Mesh{1, 1, 1, 32, 1}})
    {
        CheckGroups(*policy, mesh);
    }
}

TEST_F(CP17, LocalTransfersAlongsideUdp)
{
    auto policy = MakePolicy();
    UdpNetwork network(*policy, NetworkConfig{});
    uint32_t remote = 0;
    uint32_t self = 0;
    uint32_t empty = 0;
    network.Send({0, 1, 1031, 0}, [&] { ++remote; });
    network.Send({0, 0, 12345, 0}, [&] { ++self; });
    network.Send({1, 3, 0, 0}, [&] { ++empty; });
    Simulator::Run();
    EXPECT_EQ(remote, 1);
    EXPECT_EQ(self, 1);
    EXPECT_EQ(empty, 1);
    EXPECT_EQ(network.SentBytes(), 1031);
    EXPECT_EQ(network.ReceivedBytes(), 1031);
    EXPECT_EQ(network.Drops(), 0);
    ASSERT_EQ(network.Deliveries().size(), 1);
    CheckMessageStatistics(network);
}

TEST_F(CP17, LargeFabricWith32Workers)
{
    auto policy = MakePolicy();
    for (auto mode : {AccessMode::ServerGrouped, AccessMode::RailOptimized})
    {
        NetworkConfig config{32, "700Mbps", MicroSeconds(13)};
        config.leaves = mode == AccessMode::ServerGrouped ? 4 : 8;
        config.gpusPerServer = 8;
        config.mode = mode;
        config.fabricBandwidth = "1400Mbps";
        config.fabricDelay = MicroSeconds(7);
        CheckFabric(*policy, config);
        Simulator::Destroy();
        CheckFabricPath(*policy, config, 0, 31);
        Simulator::Destroy();
        CheckFabricAllPairs(*policy, config);
        Simulator::Destroy();
    }
}

} // namespace ns3::llmlab
