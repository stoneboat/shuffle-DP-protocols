#include "net_serialize.h"
#include "gc_protocol.h"
#include "circuit_stats.h"
#include "lcb_nodes.h"
#include "distinct_presence.h"
#include "client_noise.h"
#include "share_keys.h"
#include <climits>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <sys/stat.h>

struct SetupArgs {
    int num_clients = 2;
    std::string circuit = "treemech";
    int T = -1, D = 2, K = 8, NB = 8;
    int shares = 184;
    share_keys::Mode encryption = share_keys::Mode::common_key;
    PartitionMode partition_mode = PART_TOPOLOGICAL_BALANCED;
    double gamma = 0.2;
    std::filesystem::path out;
    std::string input_owners_file;
    std::string distinct_method;
    bool benchmark_fixture = false;
    bool sample_gaussian = false;
    bool sample_noise = false;
    bool supplied_lcb_noise = false;
    std::optional<int> fixture_word_bits;
    bool circuit_stats = false;
    std::string dump_gates;
    std::string csv_file;

    lcb::Layout lcbLayout() const {
        const auto layout = lcb::Layout::forRelease(T > 0 ? T : num_clients, D, K);
        if (!fixture_word_bits) return layout;
        if (*fixture_word_bits < layout.noise_width || *fixture_word_bits > 64)
            throw std::invalid_argument("Invalid LCB fixture word width");
        return lcb::Layout(layout.rounds, D, K, *fixture_word_bits);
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
        else if (arg == "--T") a.T = std::stoi(value());
        else if (arg == "--D") a.D = std::stoi(value());
        else if (arg == "--K") a.K = std::stoi(value());
        else if (arg == "--NB") a.NB = std::stoi(value());
        else if (arg == "--distinct-method") a.distinct_method = value();
        else if (arg == "--shares") a.shares = std::stoi(value());
        else if (arg == "--share-encryption") a.encryption = share_keys::parse(value());
        else if (arg == "--partition" || arg == "--part") a.partition_mode = parsePartitionMode(value());
        else if (arg == "--unbalanced") a.partition_mode = PART_UNBALANCED;
        else if (arg == "--gamma") a.gamma = std::stod(value());
        else if (arg == "--out") a.out = value();
        else if (arg == "--input-owners") a.input_owners_file = value();
        else if (arg == "--benchmark-fixture") a.benchmark_fixture = true;
        else if (arg == "--sample-gaussian") a.sample_gaussian = true;
        else if (arg == "--supplied-lcb-noise") a.supplied_lcb_noise = true;
        else if (arg == "--fixture-word-bits") a.fixture_word_bits = std::stoi(value());
        else if (arg == "--sample-noise") a.sample_noise = true;
        else if (arg == "--circuit-stats") a.circuit_stats = true;
        else if (arg == "--dump-gates") { a.dump_gates = value(); a.circuit_stats = true; }
        else if (arg == "--csv" || arg == "-o") a.csv_file = value();
        else throw std::invalid_argument("Unknown setup option: " + arg);
    }
    if (a.num_clients < 1 || a.shares < 2 || a.shares > INT_MAX / 2)
        throw std::invalid_argument("Expected positive client count and shares between 2 and INT_MAX/2");
    if (!a.circuit_stats && a.out.empty()) throw std::invalid_argument("--out is required");
    if (a.sample_gaussian && a.circuit != "gausssum")
        throw std::invalid_argument("--sample-gaussian requires --circuit gausssum");
    if (a.supplied_lcb_noise && (a.circuit != "lcb" || a.sample_noise))
        throw std::invalid_argument("--supplied-lcb-noise selects explicit LCB noise inputs for replay");
    if (a.fixture_word_bits && !a.supplied_lcb_noise)
        throw std::invalid_argument("--fixture-word-bits requires --supplied-lcb-noise");
    if (a.circuit == "lcb" && !a.supplied_lcb_noise) a.sample_noise = true;
    if (a.sample_noise && a.circuit != "gausssum") {
        if (!client_noise::supports(a.circuit))
            throw std::invalid_argument("--sample-noise requires gausssum, select, distinct, distincthist, or lcb");
        if (!client_noise::supportedWidth(a.circuit == "lcb" ? a.K : a.NB))
            throw std::invalid_argument("Client noise sampling requires a noise width between 1 and 30 bits");
    }
    if (a.benchmark_fixture && (a.K < 1 || a.K > 30 || a.NB < 1 || a.NB > 30 || a.D < 1))
        throw std::invalid_argument("Invalid dimensions for benchmark fixture sampling");
    if (a.circuit == "distinct") {
        if (a.num_clients < 2 || (a.num_clients & (a.num_clients - 1)) || a.K < 1 || a.NB < 1)
            throw std::invalid_argument("Distinct requires a power-of-two client count >= 2 and positive widths");
        if (a.distinct_method.empty()) a.distinct_method = "bitonic_sort";
        if (a.distinct_method != "bitonic_sort" && !(a.distinct_method == "byte_presence" && a.K == 8))
            throw std::invalid_argument("Use bitonic_sort, or byte_presence with 8-bit data");
    } else if (!a.distinct_method.empty()) {
        throw std::invalid_argument("--distinct-method requires --circuit distinct");
    }
    return a;
}

static emp::BristolFormat* buildCircuit(const SetupArgs& a) {
    int N = a.num_clients;
    int n_sort = N;
    int T = (a.T > 0) ? a.T : N;
    if (a.circuit == "treemech")
        return buildTreeMechanismCircuit(T, a.D, a.K);
    if (a.circuit == "seqsum")
        return buildSequentialSumCircuit(n_sort, a.K);
    if (a.circuit == "gausssum") {
        if (n_sort < 2 || a.K < 1 || a.K > 30 || a.NB < 1 || a.NB > 62)
            throw std::invalid_argument("Invalid Gaussian circuit dimensions");
        uint64_t max_sum = (uint64_t)n_sort * ((1ULL << a.K) - 1);
        int noise_bits = 1;
        for (auto v = max_sum; v; v >>= 1) noise_bits++;
        return buildTreeSumCircuit(n_sort, a.K, std::max(a.NB, noise_bits));
    }
    if (a.circuit == "treesum")
        return buildTreeSumCircuit(n_sort, a.K);
    if (a.circuit == "bitonic")
        return buildSortingCircuit(n_sort, a.K);
    if (a.circuit == "select")
        return buildSelectionCircuit(n_sort, a.D, a.NB);
    if (a.circuit == "lcb") {
        return lcb::buildNodeCircuit(a.lcbLayout());
    }
    if (a.circuit == "distinct") {
        if (a.distinct_method == "byte_presence") return buildDistinctBytePresence(N, a.NB);
        return buildDistinctElementsCircuit(N, a.K, a.NB);
    }
    if (a.circuit == "distincthist")
        return buildDistinctElementsHistogramCircuit(n_sort, a.K, a.NB);
    std::cerr << "Unknown circuit: " << a.circuit << std::endl;
    exit(1);
}

static std::vector<int> sampleInputBits(const SetupArgs& a, emp::BristolFormat* circ, std::mt19937& rng) {
    int total_inputs = circ->n1 + circ->n2;
    std::vector<int> bits(total_inputs);
    int N = a.num_clients;
    int K = a.K, NB = a.NB;

    if (a.circuit == "gausssum") {
        const int max_val = (1 << K) - 1;
        std::uniform_int_distribution<int> val_dist(0, max_val);
        bits.resize(N * K);
        for (int c = 0; c < N; c++) {
            int x_i = val_dist(rng);
            for (int b = 0; b < K; b++)
                bits[c * K + b] = (x_i >> b) & 1;
        }
        return bits;
    }

    if (a.circuit == "distinct" || a.circuit == "distincthist") {
        const int max_val = (1 << K) - 1;
        std::uniform_int_distribution<int> val_dist(0, max_val);
        for (int c = 0; c < N; c++) {
            int x_i = val_dist(rng);
            for (int b = 0; b < K; b++)
                bits[c * K + b] = (x_i >> b) & 1;
        }
        if (a.sample_noise) {
            bits.resize(N * K);
            return bits;
        }
        const uint32_t z_u = noise::roundedLaplace(rng, NB, 1.0);
        for (int b = 0; b < NB; b++)
            bits[N * K + b] = (z_u >> b) & 1;
        if (a.circuit == "distincthist")
            bits[N * K + NB] = 1; // constant-1 wire
        return bits;
    }

    if (a.circuit == "select") {
        // One-hot votes + Gumbel(0, 2/epsilon), biased into unsigned NB bits.
        const int D = a.D;
        std::uniform_int_distribution<int> choice_dist(0, D - 1);
        for (int i = 0; i < N; i++) {
            int pick = choice_dist(rng);
            bits[i * D + pick] = 1;
        }
        if (a.sample_noise) {
            bits.resize(N * D);
            return bits;
        }
        for (int j = 0; j < D; j++) {
            const int g_u = noise::biasedGumbel(rng, NB);
            for (int b = 0; b < NB; b++)
                bits[N * D + j * NB + b] = (g_u >> b) & 1;
        }
        return bits;
    }

    if (a.circuit == "lcb") {
        // One signed Laplace sample per Fenwick node and dimension.
        const int T = (a.T > 0) ? a.T : N;
        const int d = a.D;
        const int D = d + d * d;
        const int max_val = (1 << K) - 1;
        std::uniform_int_distribution<int> val_dist(0, max_val);

        const int total_data_bits = T * D * K;

        for (int t = 0; t < T; t++) {
            for (int dim = 0; dim < D; dim++) {
                int v = val_dist(rng);
                int base = (t * D + dim) * K;
                for (int b = 0; b < K; b++)
                    bits[base + b] = (v >> b) & 1;
            }
        }
        if (a.sample_noise) {
            bits.resize(total_data_bits);
            return bits;
        }
        const auto layout = a.lcbLayout();
        for (int i = 0; i < layout.values; ++i) {
            const uint64_t draw = noise::discreteLaplaceWord(layout.sensitivity());
            for (int b = 0; b < layout.noise_width; ++b)
                bits[total_data_bits + i * layout.noise_width + b] = (draw >> b) & 1;
        }
        return bits;
    }

    std::uniform_int_distribution<int> bit_dist(0, 1);
    for (auto& b : bits) b = bit_dist(rng);
    return bits;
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

static void writeGaussianSetup(const SetupArgs& args, const std::vector<int>& owners,
                               const std::filesystem::path& public_dir) {
    const int first_noise = args.num_clients * args.K;
    const int owner = owners.at(first_noise);
    if (!std::all_of(owners.begin() + first_noise, owners.end() - 1,
                     [owner](int other) { return other == owner; }))
        throw std::invalid_argument("All Gaussian noise wires must have the same input owner");
    const uint64_t sensitivity = (1ULL << args.K) - 1;
    const uint64_t limit = args.num_clients * sensitivity;
    const uint64_t sigma = noise::gaussianSigma(args.num_clients, sensitivity);
    std::ofstream file(public_dir / "gaussian.txt");
    file << owner << ' ' << first_noise << ' ' << limit << ' ' << sigma << '\n';
    file.close();
    if (!file) throw std::runtime_error("Cannot write Gaussian setup");
}

static client_noise::InputConfig makeNoiseConfig(const SetupArgs& args, const std::vector<int>& owners) {
    int width = args.NB;
    const int noise_end = static_cast<int>(owners.size()) - (args.circuit == "distincthist");
    int first_wire = noise_end - width;
    if (args.circuit == "select") first_wire = noise_end - args.D * width;
    if (args.circuit == "lcb") {
        const auto layout = args.lcbLayout();
        width = layout.noise_width;
        first_wire = layout.dataBits();
        if (layout.rounds > args.num_clients)
            throw std::invalid_argument("Private LCB requires a different data holder for each round");
        std::vector<bool> used(args.num_clients);
        for (int t = 0; t < layout.rounds; ++t) {
            const int data = t * layout.coordinates * layout.width;
            const int noise = first_wire + t * layout.coordinates * width;
            const int holder = owners.at(data);
            auto same = [holder](int id) { return id == holder; };
            if (used[holder] || !std::all_of(owners.begin() + data, owners.begin() + data + layout.coordinates * layout.width, same)
                || !std::all_of(owners.begin() + noise, owners.begin() + noise + layout.coordinates * width, same))
                throw std::invalid_argument("Each LCB round needs one distinct holder for its data and noise");
            used[holder] = true;
        }
        return {args.circuit, -1, first_wire, width, layout.rounds, layout.sensitivity()};
    }
    const int owner = owners.at(first_wire);
    if (!std::all_of(owners.begin() + first_wire, owners.begin() + noise_end,
                     [owner](int other) { return other == owner; }))
        throw std::invalid_argument("All noise wires must have the same input owner with --sample-noise");
    const int rounds = args.T > 0 ? args.T : args.num_clients;
    return {args.circuit, owner, first_wire, width, rounds};
}

static void writeSetup(const SetupArgs& args, emp::BristolFormat* circuit,
                       const std::vector<int>& owners) {
    const auto noise = args.sample_noise && client_noise::supports(args.circuit)
        ? std::optional{makeNoiseConfig(args, owners)} : std::nullopt;
    auto partition = computePartitionByMode(circuit, args.num_clients, args.partition_mode, args.gamma);
    const auto inputs = planShuffledInputs(partition, *circuit, owners);
    umask(0077);
    if (!std::filesystem::create_directory(args.out))
        throw std::runtime_error("Setup directory already exists: " + args.out.string());
    const auto public_dir = args.out / "public";
    const auto private_dir = args.out / "private";
    std::filesystem::create_directory(public_dir);
    if (args.circuit == "gausssum" && (args.benchmark_fixture || args.sample_gaussian || args.sample_noise))
        writeGaussianSetup(args, owners, public_dir);
    if (args.circuit == "distinct") {
        std::ofstream file(public_dir / "distinct-method.txt");
        file << args.distinct_method << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write distinct circuit method");
    }
    if (args.circuit == "lcb" && args.K <= 30) {
        std::ofstream file(public_dir / "lcb-nodes.txt");
        const auto layout = args.lcbLayout();
        file << layout.rounds << ' ' << layout.dimension << ' ' << layout.width << ' ' << layout.noise_width << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write LCB node setup");
    }
    if (noise) {
        std::ofstream file(public_dir / "noise.txt");
        file << noise->circuit << ' ' << noise->owner << ' ' << noise->first_wire << ' '
             << noise->width << ' ' << noise->rounds << ' ' << noise->scale << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write client noise setup");
    }
    for (int c = 0; c < args.num_clients; ++c) {
        auto pi = makePartitionInfo(partition, circuit, c);
        pi.shares = args.shares;
        pi.owned_inputs = inputs.owned[c];
        pi.garbled_inputs = inputs.garbled[c];
        pi.input_selections = inputs.selections[c];
        SetupFile file(partitionFile(public_dir, c), std::ios::out);
        sendPartitionInfo(&file, pi);
        file.close();
    }
    if (args.encryption == share_keys::Mode::sealed_box) {
        std::filesystem::create_directory(private_dir);
        secure_shuffler::PublicKey public_key;
        share_keys::BoxSecretKey secret;
        secure_shuffler::detail::initialize_sodium();
        if (crypto_box_keypair(public_key.data(), secret.bytes.data()) != 0)
            throw std::runtime_error("Evaluator key generation failed");
        SetupFile private_file(private_dir / "evaluator-key.bin", std::ios::out);
        private_file.send_data(secret.bytes.data(), secret.bytes.size());
        private_file.close();
        SetupFile public_file(public_dir / "key.bin", std::ios::out);
        public_file.send_data(public_key.data(), public_key.size());
        public_file.close();
    } else {
        std::ofstream file(public_dir / "share-cipher.txt");
        file << secure_shuffler::cipherName(secure_shuffler::default_cipher) << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write common-key cipher");
    }
    std::ofstream mode_file(public_dir / "share-encryption.txt");
    mode_file << share_keys::name(args.encryption) << '\n';
    mode_file.close();
    if (!mode_file) throw std::runtime_error("Cannot write share encryption mode");
    std::ofstream metadata(public_dir / "experiment.txt");
    metadata << args.num_clients << ' ' << args.circuit << ' ' << args.K << ' '
             << partitionModeName(args.partition_mode) << ' ' << totalBoundaryPins(partition) << '\n';
    metadata.close();
    if (!metadata) throw std::runtime_error("Cannot write setup metadata");
}

static void writeBenchmarkInputs(const SetupArgs& args, emp::BristolFormat* circuit,
                                 const std::vector<int>& owners) {
    std::mt19937 rng(2026);
    const auto bits = sampleInputBits(args, circuit, rng);
    std::vector<std::string> per_client(args.num_clients);
    for (size_t w = 0; w < bits.size(); ++w)
        per_client[owners[w]].push_back(bits[w] ? '1' : '0');
    const auto fixtures = args.out / "fixtures";
    std::filesystem::create_directory(fixtures);
    for (int c = 0; c < args.num_clients; ++c) {
        std::ofstream file(fixtures / ("client-" + std::to_string(c) + ".txt"));
        file << per_client[c] << '\n';
        file.close();
        if (!file) throw std::runtime_error("Cannot write benchmark input");
    }
}

int main(int argc, char** argv) try {
    if (argc == 2 && std::string_view(argv[1]) == "--print-default-share-cipher") {
        std::cout << secure_shuffler::cipherName(secure_shuffler::default_cipher) << '\n';
        return 0;
    }
    const auto args = parseArgs(argc, argv);
    const uint64_t start = monotonicNanos();
    std::unique_ptr<emp::BristolFormat> circuit(buildCircuit(args));
    if (args.circuit_stats) {
        auto stats = circuitFanoutStats(*circuit);
        auto write = [&](std::ostream& out) {
            out << "circuit,N,K,D,T,NB_requested," << CIRCUIT_STATS_HEADER << '\n';
            out << args.circuit << ',' << args.num_clients << ',' << args.K << ',' << args.D << ',' << (args.T > 0 ? args.T : args.num_clients) << ',' << args.NB << ',';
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
    if (args.benchmark_fixture) writeBenchmarkInputs(args, circuit.get(), owners);
    std::cout << std::fixed << std::setprecision(9)
              << "ARE_SETUP wall_seconds=" << double(end - start) / 1e9 << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << "[Setup] " << error.what() << '\n';
    return 1;
}
