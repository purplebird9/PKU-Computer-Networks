/* SPDX-License-Identifier: GPL-2.0-only */
#include "framework/model.h"

#include "ns3/core-module.h"
#include "ns3/point-to-point-module.h"

#include <stdexcept>

namespace ns3::llmlab
{
/** Lab implementation; signatures and contracts are documented in framework/model.h. */
class LabPolicy : public Policy
{
  public:
    Layout Topology(NodeContainer workers,
                    NodeContainer leaves,
                    NodeContainer spines,
                    const NetworkConfig& config) override
    {
        // TODO CP01/CP02: build the external IPv4 fabric for both lab scenarios.
        // Install IPv4 and the links before assigning addresses.
        // ServerGrouped selects i/gpusPerServer for the external-only baseline.
        // RailOptimized selects i%gpusPerServer. The framework adds intra-server links.
        // README.md specifies separate access/fabric link attributes and subnets.
        (void)workers;
        (void)leaves;
        (void)spines;
        (void)config;
        throw std::logic_error("TODO CP01/CP02: Topology");
    }

    Ptr<Socket> OpenSocket(Ptr<Node> node,
                           uint16_t port,
                           Callback<void, Ptr<Socket>> receive) override
    {
        // TODO CP03: create UDP socket, set receive buffer, bind and install callback.
        (void)node;
        (void)port;
        (void)receive;
        throw std::logic_error("TODO CP03: OpenSocket");
    }

    bool AttachMessageTrace(Ptr<MessageTrace> source,
                            Callback<void, uint64_t, Transfer> start,
                            Callback<void, uint64_t, Transfer> complete) override
    {
        // TODO CP04: connect MessageStart and MessageComplete on the supplied object.
        (void)source;
        (void)start;
        (void)complete;
        throw std::logic_error("TODO CP04: AttachMessageTrace");
    }

    void RecordMessage(MessageStats& stats, uint64_t id, Transfer message, bool complete) override
    {
        // TODO CP05: match events by ID; record FCT and payload goodput at completion.
        (void)stats;
        (void)id;
        (void)message;
        (void)complete;
        throw std::logic_error("TODO CP05: RecordMessage");
    }

    std::vector<uint32_t> Packetize(uint64_t bytes, uint32_t maxPayload) override
    {
        // TODO CP06: split into full payloads and an optional short final packet.
        (void)bytes;
        (void)maxPayload;
        throw std::logic_error("TODO CP06: Packetize");
    }

    bool Receive(ReceiveState& state, uint32_t chunk, uint32_t bytes, uint64_t expected) override
    {
        // TODO CP07: ignore duplicates and notify exactly once after all bytes arrive.
        (void)state;
        (void)chunk;
        (void)bytes;
        (void)expected;
        throw std::logic_error("TODO CP07: Receive");
    }

    Round ReduceScatter(const Group& group, uint64_t bytes, uint32_t step) override
    {
        // TODO CP08: Split(bytes, n); rank i sends shard (i+n-step)%n to rank (i+1)%n.
        (void)group;
        (void)bytes;
        (void)step;
        throw std::logic_error("TODO CP08: ReduceScatter");
    }

    Round AllGather(const Group& group, uint64_t bytes, uint32_t step) override
    {
        // TODO CP09: rank i initially owns shard (i+1)%n after this lab's ReduceScatter.
        // At step s send shard (i+1+n-s)%n to rank (i+1)%n.
        (void)group;
        (void)bytes;
        (void)step;
        throw std::logic_error("TODO CP09: AllGather");
    }

    Round AllToAll(const Group& group, const Matrix& bytes, uint32_t step) override
    {
        // TODO CP13: i sends bytes[i][(i+step+1)%n] to that group-local destination.
        (void)group;
        (void)bytes;
        (void)step;
        throw std::logic_error("TODO CP13: AllToAll");
    }

    ParallelGroups Groups(const Mesh& mesh) override
    {
        // TODO CP16: create TP, CP, PP, EP and dense-gradient groups from mesh coordinates.
        // Mesh::Rank is supplied. Group members follow ascending varied coordinates.
        (void)mesh;
        throw std::logic_error("TODO CP16: Groups");
    }

    TaskId Dp(Graph& graph,
              const Group& group,
              uint32_t iterations,
              Time compute,
              uint64_t gradient,
              Deps deps) override
    {
        // TODO CP10: each iteration computes on every rank, AllReduces, then repeats.
        (void)graph;
        (void)group;
        (void)iterations;
        (void)compute;
        (void)gradient;
        (void)deps;
        throw std::logic_error("TODO CP10: Dp");
    }

    TaskId Tp(Graph& graph,
              const Group& group,
              uint32_t layers,
              Time compute,
              uint64_t activation,
              Deps deps) override
    {
        // TODO CP11: each simplified layer computes on every rank then AllReduces.
        (void)graph;
        (void)group;
        (void)layers;
        (void)compute;
        (void)activation;
        (void)deps;
        throw std::logic_error("TODO CP11: Tp");
    }

    Deps Pp(Graph& graph,
            const Group& stages,
            uint32_t microbatches,
            Time compute,
            uint64_t activation,
            Deps deps) override
    {
        // TODO CP12: follow the forward and backward loops in README.md.
        // The supplied executor enforces per-worker compute exclusivity.
        (void)graph;
        (void)stages;
        (void)microbatches;
        (void)compute;
        (void)activation;
        (void)deps;
        throw std::logic_error("TODO CP12: Pp");
    }

    TaskId Ep(Graph& graph,
              const Group& group,
              const Matrix& tokens,
              uint64_t tokenBytes,
              Time perToken,
              Deps deps) override
    {
        // TODO CP14: dispatch bytes=tokens*tokenBytes; compute by column sums;
        // combine bytes=transpose(dispatch). Exchange uses your AllToAll round plan.
        (void)graph;
        (void)group;
        (void)tokens;
        (void)tokenBytes;
        (void)perToken;
        (void)deps;
        throw std::logic_error("TODO CP14: Ep");
    }

    Deps Cp(Graph& graph, const Group& group, uint64_t kvBytes, Time compute, Deps deps) override
    {
        // TODO CP15: keep Q local; compute against each KV shard in ring order.
        // At step s, position i holds shard (i+n-s)%n. Forward it after computing.
        // Next compute waits for the incoming shard and the previous local compute.
        (void)graph;
        (void)group;
        (void)kvBytes;
        (void)compute;
        (void)deps;
        throw std::logic_error("TODO CP15: Cp");
    }
};

std::unique_ptr<Policy>
MakePolicy()
{
    return std::make_unique<LabPolicy>();
}
} // namespace ns3::llmlab
