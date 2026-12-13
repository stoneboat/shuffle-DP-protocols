#include "net_serialize.h"
#include "partition.h"
#include "circuits/build_tree_sum.h"
#include "circuits/build_dp_selection.h"
#include "circuits/build_distinct_elements.h"
#include "circuit_stats.h"
#include "lcb_nodes.h"
#include "circuits/build_distinct_byte_presence.h"
#include <climits>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sys/stat.h>

struct SetupArgs {
    int num_clients = 0;
    std::string circuit;
    int D = 2, K = 8;
    static constexpr int NB = 8;
    std::string partition = "min_max_in";
    std::filesystem::path out;
    std::string input_owners_file;
    std::string distinct_method = "byte_presence";
    bool partition_stats = false;
    bool circuit_stats = false;
    std::string dump_gates;
    std::string csv_file;

    lcb::Layout lcbLayout() const {
        return lcb::Layout::forRelease(num_clients, D, K);
    }
};

static SetupArgs parseArgs(int argc, char** argv) {
    SetupArgs a;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        auto value = [&]() {
            if (++i >= argc) throw std::invalid_argument("Missing value for " + arg);
            return argv[i];
        };
        if (arg == "--clients" || arg == "-n") a.num_clients = std::stoi(value());
        else if (arg == "--circuit" || arg == "-c") a.circuit = value();
        else if (arg == "--D") a.D = std::stoi(value());
        else if (arg == "--K") a.K = std::stoi(value());
        else if (arg == "--distinct-method") a.distinct_method = value();
        else if (arg == "--partition") a.partition = value();
        else if (arg == "--out") a.out = value();
        else if (arg == "--input-owners") a.input_owners_file = value();
        else if (arg == "--partition-stats") a.partition_stats = true;
        else if (arg == "--circuit-stats") a.circuit_stats = true;
        else if (arg == "--dump-gates") { a.dump_gates = value(); a.circuit_stats = true; }
        else if (arg == "--csv" || arg == "-o") a.csv_file = value();
        else throw std::invalid_argument("Unknown setup option: " + arg);
    }
    if (a.num_clients < 2 || a.K < 1 || a.K > 30 || a.D < 1)
        throw std::invalid_argument("Invalid client count or circuit dimensions");
    if (!a.circuit_stats && !a.partition_stats && a.out.empty())
        throw std::invalid_argument("--out is required");
    if (a.partition != "unbal" && a.partition != "min_max_in")
        throw std::invalid_argument("Expected unbal or min_max_in");
    if (a.circuit == "distinct" && ((a.num_clients & (a.num_clients - 1)) || a.K != 8 ||
        (a.distinct_method != "byte_presence" && a.distinct_method != "bitonic_sort")))
        throw std::invalid_argument("Distinct requires a power of two, byte inputs and a known method");
    return a;
}

static emp::BristolFormat* buildCircuit(const SetupArgs& a) {
    const int N = a.num_clients;
    if (a.circuit == "gausssum") {
        uint64_t max_sum = uint64_t(N) * ((1ULL << a.K) - 1);
        int noise_bits = 1;
        for (auto v = max_sum; v; v >>= 1) noise_bits++;
        return buildTreeSumCircuit(N, a.K, std::max(a.NB, noise_bits));
    }
    if (a.circuit == "select") return buildSelectionCircuit(N, a.D, a.NB);
    if (a.circuit == "lcb") return lcb::buildNodeCircuit(a.lcbLayout());
    if (a.circuit == "distinct") {
        if (a.distinct_method == "byte_presence") return buildDistinctBytePresence(N, a.NB);
        return buildDistinctElementsCircuit(N, a.K, a.NB);
    }
    throw std::invalid_argument("Unknown circuit: " + a.circuit);
}

// Figure 4 counts inter-partition wires after primary inputs have been routed
// separately. The public input owner IDs do not affect these counts.
static void partitionStats(emp::BristolFormat* circuit, int n) {
    const std::vector<int> owners(circuit->n1 + circuit->n2, 0);
    auto report = [&](const char* name, GlobalPartition part) {
        planShuffledInputs(part, *circuit, owners);
        size_t worst = 0;
        for (const auto& incoming : part.boundary_in) worst = std::max(worst, incoming.size());
        std::cout << name << ',' << worst << '\n';
    };
    report("topo_bal", computePartition(circuit, n, true));
    report("nonxor_bal", computePartitionNonXOR(circuit, n));
    report("min_max_in", computePartitionMinMaxBoundary(circuit, n));
}

static std::vector<int> readInputOwners(const SetupArgs& args, int total_inputs) {
    if (args.input_owners_file.empty())
        throw std::invalid_argument("--input-owners is required");
    std::filesystem::path path(args.input_owners_file);
    if (std::filesystem::is_directory(path))
        path /= args.circuit + "-" + std::to_string(args.num_clients) + ".txt";
    std::ifstream file(path);
    if (!file) throw std::invalid_argument("Cannot read input owners from " + path.string());
    std::vector<int> owners;
    for (std::string token; file >> token;) {
        size_t end;
        int owner = std::stoi(token, &end);
        if (end != token.size() || owner < 0 || owner >= args.num_clients)
            throw std::invalid_argument("Invalid input owner in " + path.string());
        owners.push_back(owner);
    }
    if (!file.eof() || owners.size() != (size_t)total_inputs)
        throw std::invalid_argument("Expected one input owner per wire in " + path.string());
    return owners;
}

static void writeSetup(const SetupArgs& args, emp::BristolFormat* circuit,
                       const std::vector<int>& owners) {
    auto partition = args.partition == "unbal"
        ? computePartition(circuit, args.num_clients, false)
        : computePartitionMinMaxBoundary(circuit, args.num_clients);
    const auto inputs = planShuffledInputs(partition, *circuit, owners);
    umask(0077);
    if (!std::filesystem::create_directory(args.out))
        throw std::runtime_error("Setup directory already exists: " + args.out.string());
    const auto public_dir = args.out / "public";
    std::filesystem::create_directory(public_dir);
    if (args.circuit == "distinct") {
        std::ofstream file(public_dir / "distinct-method.txt");
        file << args.distinct_method << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write distinct circuit method");
    }
    if (args.circuit == "lcb") {
        std::ofstream file(public_dir / "lcb-nodes.txt");
        const auto layout = args.lcbLayout();
        file << layout.rounds << ' ' << layout.dimension << ' ' << layout.width << ' ' << layout.noise_width << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write LCB node setup");
    }
    for (int c = 0; c < args.num_clients; ++c) {
        auto pi = makePartitionInfo(partition, circuit, c);
        pi.owned_inputs = inputs.owned[c];
        pi.garbled_inputs = inputs.garbled[c];
        pi.input_selections = inputs.selections[c];
        SetupFile file(partitionFile(public_dir, c), std::ios::out);
        sendPartitionInfo(&file, pi);
        file.close();
    }
    std::ofstream metadata(public_dir / "experiment.txt");
    metadata << args.num_clients << ' ' << args.circuit << ' ' << args.K << ' '
             << args.partition << ' ' << totalBoundaryPins(partition) << '\n';
    metadata.close();
    if (!metadata) throw std::runtime_error("Cannot write setup metadata");
}

int main(int argc, char** argv) try {
    const auto args = parseArgs(argc, argv);
    const uint64_t start = monotonicNanos();
    std::unique_ptr<emp::BristolFormat> circuit(buildCircuit(args));
    if (args.partition_stats) {
        partitionStats(circuit.get(), args.num_clients);
        return 0;
    }
    if (args.circuit_stats) {
        auto stats = circuitFanoutStats(*circuit);
        auto write = [&](std::ostream& out) {
            out << "circuit,N,K,D,T,NB_requested," << CIRCUIT_STATS_HEADER << '\n';
            out << args.circuit << ',' << args.num_clients << ',' << args.K << ',' << args.D << ',' << args.num_clients << ',' << args.NB << ',';
            writeCircuitStatsRow(out, *circuit, stats);
        };
        write(std::cout);
        if (!args.csv_file.empty()) {
            std::ofstream out(args.csv_file);
            if (!out) throw std::runtime_error("Cannot open circuit stats CSV");
            write(out);
        }
        if (!args.dump_gates.empty()) {
            std::ofstream out(args.dump_gates);
            if (!out) throw std::runtime_error("Cannot open gate dump CSV");
            writeCircuitGates(out, *circuit, stats);
        }
        return 0;
    }

    const auto owners = readInputOwners(args, circuit->n1 + circuit->n2);
    writeSetup(args, circuit.get(), owners);
    const uint64_t end = monotonicNanos();
    std::cout << std::fixed << std::setprecision(9)
              << "ARE_SETUP wall_seconds=" << double(end - start) / 1e9 << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << "[Setup] " << error.what() << '\n';
    return 1;
}
