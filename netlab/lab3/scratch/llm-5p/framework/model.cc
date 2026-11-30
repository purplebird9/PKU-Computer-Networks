/* SPDX-License-Identifier: GPL-2.0-only */
#include "model.h"

#include <numeric>
#include <stdexcept>

namespace ns3::llmlab
{
NS_OBJECT_ENSURE_REGISTERED(MessageTrace);

TypeId
MessageTrace::GetTypeId()
{
    static TypeId tid =
        TypeId("ns3::llmlab::MessageTrace")
            .SetParent<Object>()
            .SetGroupName("Ns3Lab")
            .AddConstructor<MessageTrace>()
            .AddTraceSource("MessageStart",
                            "A nonempty remote message enters the sender queue.",
                            MakeTraceSourceAccessor(&MessageTrace::m_start),
                            "ns3::llmlab::MessageTrace::EventCallback")
            .AddTraceSource("MessageComplete",
                            "The destination has received the full message payload.",
                            MakeTraceSourceAccessor(&MessageTrace::m_complete),
                            "ns3::llmlab::MessageTrace::EventCallback");
    return tid;
}

void
MessageTrace::Start(uint64_t id, Transfer message)
{
    m_start(id, message);
}

void
MessageTrace::Complete(uint64_t id, Transfer message)
{
    m_complete(id, message);
}

TaskId
Graph::Add(Task task)
{
    for (auto dep : task.deps)
    {
        if (dep >= m_tasks.size())
        {
            throw std::invalid_argument("Dependency must refer to an earlier task");
        }
    }
    m_tasks.push_back(std::move(task));
    return m_tasks.size() - 1;
}

TaskId
Graph::Compute(uint32_t rank, Time time, Deps deps, const std::string& label)
{
    Task task{};
    task.kind = Kind::Compute;
    task.group = {rank};
    task.duration = time;
    task.deps = std::move(deps);
    task.label = label;
    return Add(std::move(task));
}

TaskId
Graph::Send(Transfer transfer, Deps deps, const std::string& label)
{
    Task task{};
    task.kind = Kind::Send;
    task.transfer = transfer;
    task.deps = std::move(deps);
    task.label = label;
    return Add(std::move(task));
}

TaskId
Graph::Collective(Kind kind, Group group, uint64_t bytes, Deps deps, const std::string& label)
{
    if (group.empty())
    {
        throw std::invalid_argument("Empty communicator");
    }
    Task task{};
    task.kind = kind;
    task.group = std::move(group);
    task.bytes = bytes;
    task.deps = std::move(deps);
    task.label = label;
    return Add(std::move(task));
}

TaskId
Graph::Exchange(Group group, Matrix matrix, Deps deps, const std::string& label)
{
    if (matrix.size() != group.size() || group.empty())
    {
        throw std::invalid_argument("AllToAllV matrix must match communicator");
    }
    for (const auto& row : matrix)
    {
        if (row.size() != group.size())
        {
            throw std::invalid_argument("AllToAllV matrix must be square");
        }
    }
    Task task{};
    task.kind = Kind::AllToAllV;
    task.group = std::move(group);
    task.matrix = std::move(matrix);
    task.deps = std::move(deps);
    task.label = label;
    return Add(std::move(task));
}

const std::vector<Task>&
Graph::Tasks() const
{
    return m_tasks;
}

std::vector<uint64_t>
Split(uint64_t bytes, uint32_t count)
{
    if (count == 0)
    {
        throw std::invalid_argument("Cannot split into zero shards");
    }
    std::vector<uint64_t> sizes(count, bytes / count);
    for (uint32_t i = 0; i < bytes % count; ++i)
    {
        ++sizes[i];
    }
    return sizes;
}

uint32_t
Mesh::Rank(uint32_t d, uint32_t p, uint32_t c, uint32_t t) const
{
    return ((d * pipeline + p) * context + c) * tensor + t;
}

void
BuildHybrid(Policy& policy, Graph& graph, uint32_t microbatches, uint32_t scale)
{
    // A prescribed synthetic workload, not a complete Transformer implementation.
    Deps phase;
    for (TaskId i = 0; i < graph.Tasks().size(); ++i)
    {
        phase.push_back(i);
    }
    auto groups = policy.Groups(HYBRID_MESH);
    std::vector<TaskId> tensorEnds(HYBRID_WORKERS);
    for (const auto& group : groups.tensor)
    {
        auto end = policy.Tp(graph, group, 1, MicroSeconds(3), 2051 * scale, phase);
        for (auto rank : group)
        {
            tensorEnds.at(rank) = end;
        }
    }
    Deps attention;
    for (const auto& group : groups.context)
    {
        std::set<TaskId> inputs;
        for (auto rank : group)
        {
            inputs.insert(tensorEnds.at(rank));
        }
        auto ends = policy.Cp(graph,
                              group,
                              1031 * scale,
                              MicroSeconds(2),
                              Deps(inputs.begin(), inputs.end()));
        attention.insert(attention.end(), ends.begin(), ends.end());
    }
    Deps experts;
    for (const auto& group : groups.expert)
    {
        experts.push_back(
            policy.Ep(graph, group, {{1, 3}, {2, 0}}, 257 * scale, MicroSeconds(1), attention));
    }
    Deps pipeline;
    for (const auto& group : groups.pipeline)
    {
        auto ends = policy.Pp(graph, group, microbatches, MicroSeconds(4), 3073 * scale, experts);
        pipeline.insert(pipeline.end(), ends.begin(), ends.end());
    }
    for (const auto& group : groups.gradient)
    {
        policy.Dp(graph, group, 1, MicroSeconds(2), 4099 * scale, pipeline);
    }
}
} // namespace ns3::llmlab
