/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NS3LAB_MODEL_H
#define NS3LAB_MODEL_H

#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/nstime.h"
#include "ns3/socket.h"
#include "ns3/traced-callback.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ns3::llmlab
{
/** @defgroup ns3lab LLM training communication teaching lab */
using Group = std::vector<uint32_t>;               ///< Ordered worker ranks in a communicator.
using TaskId = uint32_t;                           ///< Index in the task graph.
using Deps = std::vector<TaskId>;                  ///< Predecessor task indices.
using Matrix = std::vector<std::vector<uint64_t>>; ///< Source/destination byte counts.

/** One logical message; bytes exclude all protocol headers. */
struct Transfer
{
    uint32_t src;   ///< Source worker rank.
    uint32_t dst;   ///< Destination worker rank.
    uint64_t bytes; ///< Payload size.
    uint32_t chunk; ///< Logical tensor shard or original KV owner, separate from packet index.
    bool operator==(const Transfer&) const = default;
};

using Round = std::vector<Transfer>; ///< Concurrent messages in one collective round.

/** Dense-layer device mesh; expert groups subdivide the data dimension. */
struct Mesh
{
    uint32_t data{2};     ///< Data-parallel degree.
    uint32_t pipeline{2}; ///< Pipeline stages.
    uint32_t context{2};  ///< Context-parallel degree.
    uint32_t tensor{2};   ///< Tensor-parallel degree.
    uint32_t expert{2};   ///< Expert degree; must divide data.
    /** @param d Data coordinate. @param p Pipeline coordinate.
     * @param c Context coordinate. @param t Tensor coordinate. @return Global rank. */
    uint32_t Rank(uint32_t d, uint32_t p, uint32_t c, uint32_t t) const;
};

/** Communicators for the five strategies in this assignment. */
struct ParallelGroups
{
    std::vector<Group> tensor;   ///< Vary t with d/p/c fixed.
    std::vector<Group> context;  ///< Vary c with d/p/t fixed.
    std::vector<Group> pipeline; ///< Vary p with d/c/t fixed.
    std::vector<Group> expert;   ///< Vary d within expert-sized blocks, p/c/t fixed.
    std::vector<Group> gradient; ///< Vary d and c, with p/t fixed.
};

/** Endpoint placement on a common leaf-spine fabric. */
enum class AccessMode
{
    ServerGrouped, ///< GPUs from one logical server attach to the same leaf.
    RailOptimized  ///< GPUs with the same server-local index attach to the same leaf.
};

/** User-controlled network configuration. */
struct NetworkConfig
{
    uint32_t workers{4};                        ///< GPU/network endpoints, excluding fabric nodes.
    std::string bandwidth{"400Gbps"};           ///< Worker-to-leaf data rate.
    Time delay{MicroSeconds(5)};                ///< Worker-to-leaf propagation delay.
    uint32_t leaves{4};                         ///< Number of leaf nodes.
    uint32_t spines{2};                         ///< Number of spine nodes.
    uint32_t gpusPerServer{4};                  ///< GPUs per server: 1, 2, 4, or 8; must divide workers.
    AccessMode mode{AccessMode::ServerGrouped}; ///< GPU-to-leaf placement rule.
    std::string fabricBandwidth{"800Gbps"};     ///< Leaf-to-spine data rate.
    Time fabricDelay{MicroSeconds(2)};          ///< Leaf-to-spine propagation delay.
    uint32_t externalPacingFactor{2};           ///< Multiplier on the external frame transmit time.
};

/** Worker address and device mapping produced by the topology assignment. */
struct Layout
{
    std::vector<Ipv4Address> addresses; ///< One external IPv4 address per worker.
    NetDeviceContainer devices;         ///< Link-end devices of the external fabric.
};

/** One completed network message, measured from enqueue to last payload arrival. */
struct MessageSample
{
    uint64_t id;       ///< Unique message ID within one transport instance.
    Transfer message;  ///< Endpoints, payload size, and logical shard.
    Time start;        ///< Enqueue time, including sender waiting in the measurement.
    Time finish;       ///< Last payload receive time.
    Time fct;          ///< Message completion time: finish - start.
    double goodputBps; ///< Payload bits divided by FCT in seconds.
};

/** Message metrics for one transport instance. */
struct MessageStats
{
    std::map<uint64_t, Time> pending;   ///< Start times of messages not yet complete.
    uint64_t messages{0};               ///< Completed network message count.
    uint64_t bytes{0};                  ///< Completed payload bytes, excluding protocol headers.
    std::vector<MessageSample> samples; ///< Records in completion notification order.
};

/** Teacher-provided application-level trace sources; local/empty messages are excluded. */
class MessageTrace : public Object
{
  public:
    /** @return Runtime type exposing MessageStart and MessageComplete. */
    static TypeId GetTypeId();
    /** Trace sink signature. @param id Message ID. @param message Payload and endpoints. */
    using EventCallback = void (*)(uint64_t id, Transfer message);
    /** Emit enqueue notification. @param id Message ID. @param message Payload and endpoints. */
    void Start(uint64_t id, Transfer message);
    /** Emit receive completion. @param id Message ID. @param message Payload and endpoints. */
    void Complete(uint64_t id, Transfer message);

  private:
    TracedCallback<uint64_t, Transfer> m_start;    ///< Enqueue notifications.
    TracedCallback<uint64_t, Transfer> m_complete; ///< Last payload receive notifications.
};

/** State for a single incoming logical message. */
struct ReceiveState
{
    std::set<uint32_t> seen; ///< Unique packet indices within the message.
    uint64_t bytes{0};       ///< Unique payload bytes received.
    bool complete{false};    ///< Whether completion was already reported.
};

/** Available teacher-defined task types. */
enum class Kind
{
    Compute,
    Send,
    ReduceScatter,
    AllGather,
    AllReduce,
    AllToAllV
};

/** Immutable task description consumed by the supplied executor. */
struct Task
{
    Kind kind;                 ///< Operation type.
    std::string label;         ///< Stable human-readable operation name.
    Group group;               ///< Participant ranks; compute uses one rank.
    uint64_t bytes{0};         ///< Full tensor size for ring collectives.
    Time duration{Seconds(0)}; ///< Compute duration.
    Transfer transfer{};       ///< Point-to-point message.
    Matrix matrix;             ///< AllToAllV byte matrix in group-local order.
    Deps deps;                 ///< All predecessors must finish before starting.
};

/** Small append-only dependency graph; the executor enforces compute exclusivity. */
class Graph
{
  public:
    /** @param rank Worker. @param time Duration. @param deps Dependencies.
     * @param label Name. @return New task index. */
    TaskId Compute(uint32_t rank, Time time, Deps deps, const std::string& label);
    /** @param transfer Message. @param deps Dependencies. @param label Name.
     * @return New task index. */
    TaskId Send(Transfer transfer, Deps deps, const std::string& label);
    /** @param kind Collective type. @param group Ranks. @param bytes Full tensor size.
     * @param deps Dependencies. @param label Name. @return New task index. */
    TaskId Collective(Kind kind, Group group, uint64_t bytes, Deps deps, const std::string& label);
    /** @param group Ranks. @param matrix Byte counts. @param deps Dependencies.
     * @param label Name. @return New task index. */
    TaskId Exchange(Group group, Matrix matrix, Deps deps, const std::string& label);
    /** @return Immutable task list. */
    const std::vector<Task>& Tasks() const;

  private:
    /** @param task Validated task. @return New task index. */
    TaskId Add(Task task);
    std::vector<Task> m_tasks; ///< Append-only task storage.
};

/** Interface for topology, transport, and parallelism implementations. */
class Policy
{
  public:
    virtual ~Policy() = default;
    /** Install a routed leaf-spine fabric. Install IPv4 and the links before assigning addresses.
     * @param workers GPU/network endpoints.
     * @param leaves Leaf nodes. @param spines Spine nodes. @param config Network settings.
     * @return Worker addresses and all link-end devices. */
    virtual Layout Topology(NodeContainer workers,
                            NodeContainer leaves,
                            NodeContainer spines,
                            const NetworkConfig& config) = 0;
    /** Open a UDP endpoint. @param node Worker node with an installed Internet stack.
     * @param port Local port. @param receive Receive callback, possibly null.
     * @return Socket bound to any IPv4 address with a 16 MiB receive buffer. */
    virtual Ptr<Socket> OpenSocket(Ptr<Node> node,
                                   uint16_t port,
                                   Callback<void, Ptr<Socket>> receive) = 0;
    /** Connect both message trace sources. @param source Teacher trace object.
     * @param start Enqueue callback. @param complete Receive completion callback.
     * @return Whether both connections succeeded. */
    virtual bool AttachMessageTrace(Ptr<MessageTrace> source,
                                    Callback<void, uint64_t, Transfer> start,
                                    Callback<void, uint64_t, Transfer> complete) = 0;
    /** Account for a message event at Simulator::Now(). @param stats Per-transport state.
     * @param id Message ID. @param message Payload and endpoints.
     * @param complete False for start, true for completion; events are unique and paired. */
    virtual void RecordMessage(MessageStats& stats, uint64_t id, Transfer message, bool complete) = 0;
    /** Plan packet payloads. @param bytes Message bytes. @param maxPayload Maximum payload.
     * @return Full-size packets followed by at most one short tail; empty for zero bytes. */
    virtual std::vector<uint32_t> Packetize(uint64_t bytes, uint32_t maxPayload) = 0;
    /** Account for one packet. @param state Message state. @param chunk Packet index.
     * @param bytes Packet payload. @param expected Full message payload.
     * @return True exactly once, when the message becomes complete. */
    virtual bool Receive(ReceiveState& state,
                         uint32_t chunk,
                         uint32_t bytes,
                         uint64_t expected) = 0;
    /** @param group Ordered ranks. @param bytes Full tensor size. @param step Ring step.
     * @return Messages for this ReduceScatter step. */
    virtual Round ReduceScatter(const Group& group, uint64_t bytes, uint32_t step) = 0;
    /** @param group Ordered ranks. @param bytes Full tensor size. @param step Ring step.
     * @return Messages for this AllGather step. */
    virtual Round AllGather(const Group& group, uint64_t bytes, uint32_t step) = 0;
    /** @param group Ordered ranks. @param bytes Source/destination payload matrix.
     * @param step Exchange round, 0..P-2. @return P messages, including zero-byte entries. */
    virtual Round AllToAll(const Group& group, const Matrix& bytes, uint32_t step) = 0;
    /** @param mesh Valid device dimensions. @return All ordered communicators. */
    virtual ParallelGroups Groups(const Mesh& mesh) = 0;
    /** Append DP iterations. @param graph Output graph. @param group Workers.
     * @param iterations Iterations. @param compute Per-worker compute duration.
     * @param gradient Full gradient bytes. @param deps Initial dependencies.
     * @return Last synchronization task. */
    virtual TaskId Dp(Graph& graph,
                      const Group& group,
                      uint32_t iterations,
                      Time compute,
                      uint64_t gradient,
                      Deps deps) = 0;
    /** Append simplified TP layers. @param graph Output graph. @param group TP workers.
     * @param layers Layer count. @param compute Per-worker layer compute duration.
     * @param activation Full activation bytes. @param deps Initial dependencies.
     * @return Last layer synchronization. */
    virtual TaskId Tp(Graph& graph,
                      const Group& group,
                      uint32_t layers,
                      Time compute,
                      uint64_t activation,
                      Deps deps) = 0;
    /** Append GPipe. Transfer::chunk is ignored for PP sends; zero is recommended.
     * @param graph Output graph. @param stages Ordered stage workers.
     * @param microbatches Count. @param compute Per-stage, per-microbatch duration in
     * each direction. @param activation Bytes per stage boundary in each direction.
     * @param deps Initial dependencies. @return All backward compute completions. */
    virtual Deps Pp(Graph& graph,
                    const Group& stages,
                    uint32_t microbatches,
                    Time compute,
                    uint64_t activation,
                    Deps deps) = 0;
    /** Append a top-1 MoE forward block. @param graph Output graph. @param group EP ranks.
     * @param tokens Source/destination token counts. @param tokenBytes Bytes per token.
     * @param perToken Expert compute time per incoming token. @param deps Dependencies.
     * @return Combine task. */
    virtual TaskId Ep(Graph& graph,
                      const Group& group,
                      const Matrix& tokens,
                      uint64_t tokenBytes,
                      Time perToken,
                      Deps deps) = 0;
    /** Append a forward Ring-KV attention block. @param graph Output graph.
     * @param group Ordered CP ranks. @param kvBytes Full K+V bytes for this TP shard.
     * @param compute Compute time for a pair of nonempty local Q and KV blocks.
     * @param deps Initial dependencies. @return Final attention tasks, one per CP rank. */
    virtual Deps Cp(Graph& graph,
                    const Group& group,
                    uint64_t kvBytes,
                    Time compute,
                    Deps deps) = 0;
};

/** @return The implementation selected at link time; never a runtime grading switch. */
std::unique_ptr<Policy> MakePolicy();
/** @param bytes Full tensor bytes. @param count Shard count.
 * @return Balanced sizes, assigning remainder bytes to the first shards. */
std::vector<uint64_t> Split(uint64_t bytes, uint32_t count);
inline constexpr Mesh HYBRID_MESH{4, 2, 2, 2, 2}; ///< Mesh for the fixed hybrid workload.
/** Worker count for the fixed hybrid workload. */
inline constexpr uint32_t HYBRID_WORKERS = HYBRID_MESH.data * HYBRID_MESH.pipeline *
                                           HYBRID_MESH.context * HYBRID_MESH.tensor;
/** Append a fixed teacher-defined hybrid graph. @param policy Strategy implementation.
 * @param graph Output graph. @param microbatches GPipe microbatches.
 * @param scale Payload multiplier. */
void BuildHybrid(Policy& policy, Graph& graph, uint32_t microbatches = 2, uint32_t scale = 1);
} // namespace ns3::llmlab
#endif
