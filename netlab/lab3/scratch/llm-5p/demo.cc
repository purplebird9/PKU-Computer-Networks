/* SPDX-License-Identifier: GPL-2.0-only */
#include "framework/runtime.h"

#include "ns3/core-module.h"

#include <iostream>
#include <stdexcept>

using namespace ns3;
using namespace ns3::llmlab;

int
main(int argc, char* argv[])
{
    bool fixed = false;
    std::string topology = "leaf-spine";
    NetworkConfig config{HYBRID_WORKERS};
    config.gpusPerServer = 8;
    CommandLine cmd(__FILE__);
    cmd.AddValue("fixed", "Use fixed-delay backend instead of packet simulation", fixed);
    cmd.AddValue("topology", "Scenario: external-only leaf-spine or rail with intra-server links",
                 topology);
    cmd.AddValue("externalPacingFactor",
                 "External frame transmit-time multiplier (1 for line rate, 2 for half rate)",
                 config.externalPacingFactor);
    cmd.Parse(argc, argv);
    int status = 1;
    try
    {
        std::optional<IntraServerConfig> intraServer;
        if (topology == "rail")
        {
            config.mode = AccessMode::RailOptimized;
            config.leaves = config.gpusPerServer;
            intraServer.emplace();
        }
        else if (topology != "leaf-spine")
        {
            throw std::invalid_argument("topology must be leaf-spine or rail");
        }
        auto policy = MakePolicy();
        Graph graph;
        BuildHybrid(*policy, graph);
        {
            std::unique_ptr<UdpNetwork> network;
            if (!fixed)
            {
                network = std::make_unique<UdpNetwork>(*policy, config, intraServer);
            }
            Executor executor(graph, *policy, network.get());
            executor.Run();
            Time end;
            for (const auto& event : executor.Events())
            {
                end = std::max(end, event.finish);
            }
            std::cout << "topology=" << topology << " tasks=" << graph.Tasks().size()
                      << " complete=" << executor.Complete()
                      << " finish_us=" << end.GetMicroSeconds();
            if (network)
            {
                std::cout << " sent=" << network->SentBytes()
                          << " received=" << network->ReceivedBytes()
                          << " intra_sent=" << network->IntraServerSentBytes()
                          << " intra_received=" << network->IntraServerReceivedBytes()
                          << " drops=" << network->Drops();
                const auto& metrics = network->MessageStatistics();
                Time totalFct;
                for (const auto& sample : metrics.samples)
                {
                    totalFct += sample.fct;
                }
                std::cout << " messages=" << metrics.messages;
                if (metrics.messages > 0)
                {
                    std::cout << " mean_fct_us="
                              << totalFct.GetSeconds() * 1e6 / metrics.messages;
                }
            }
            std::cout << '\n';
            status = executor.Complete() && (!network || network->Drops() == 0) ? 0 : 1;
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
    }
    Simulator::Destroy();
    return status;
}
