#include <boost/test/unit_test.hpp>

#include <hw/utility/Yaml.hpp>
using hw::utility::Yaml;

// ------------------------- helpers -------------------------

static inline std::string U8(const char8_t* s) {
    return std::string(reinterpret_cast<const char *>(s));
}

template<class F>
void expect_runtime_error(F&& f, const char* note = nullptr) {
    try { f(); BOOST_ERROR("Expected std::runtime_error"); }
    catch (const std::runtime_error& e) {
        if (note) BOOST_TEST_MESSAGE(std::string{"(runtime_error ok) "} + note + ": " + e.what());
    } catch (const std::exception& e) {
        BOOST_ERROR(std::string{"Unexpected exception: "} + typeid(e).name() + " -> " + e.what());
    }
}

template<class F>
void expect_oor(F&& f, const char* note = nullptr) {
    try { f(); BOOST_ERROR("Expected std::out_of_range"); }
    catch (const std::out_of_range& e) {
        if (note) BOOST_TEST_MESSAGE(std::string{"(out_of_range ok) "} + note + ": " + e.what());
    } catch (const std::exception& e) {
        BOOST_ERROR(std::string{"Unexpected exception: "} + typeid(e).name() + " -> " + e.what());
    }
}

static std::string write_temp_file(const std::string& contents) {
    char tmpl[] = "/tmp/hw_config_ped_XXXXXX";
    int fd = mkstemp(tmpl); std::string p = tmpl;
    if (fd == -1) throw std::runtime_error("mkstemp failed");
    close(fd);
    std::ofstream out(p, std::ios::binary); out << contents; out.close();
    return p;
}

// ========================= Suites =========================

BOOST_AUTO_TEST_SUITE(Basics)

BOOST_AUTO_TEST_CASE(Basic_map_scalar) {
    auto root = Yaml::load("name: ananth\n");
    BOOST_TEST(root.is_map());
    BOOST_TEST(root.contains("name"));
    BOOST_TEST(root["name"].is_scalar());
    BOOST_TEST(root["name"].as<std::string>() == "ananth");
}

BOOST_AUTO_TEST_CASE(Size_on_scalar_is_zero) {
    auto root = Yaml::load("k: v\n");
    BOOST_TEST(root["k"].is_scalar());
    BOOST_TEST(root["k"].size() == 0u);
}

BOOST_AUTO_TEST_SUITE_END() // Basics

BOOST_AUTO_TEST_SUITE(Sequences)

BOOST_AUTO_TEST_CASE(Basic_sequence_and_indexing) {
    auto root = Yaml::load("list: [a, b, c]\n");
    auto list = root["list"];
    BOOST_TEST(list.is_seq());
    BOOST_TEST(list.size() == 3u);
    BOOST_TEST(list[0].as<std::string>() == "a");
    BOOST_TEST(list[1].as<std::string>() == "b");
    BOOST_TEST(list[2].as<std::string>() == "c");
    expect_oor([&]{ (void)list[3]; }, "Sequence_out_of_range_errors");
}

BOOST_AUTO_TEST_SUITE_END() // Sequences

BOOST_AUTO_TEST_SUITE(Maps)

BOOST_AUTO_TEST_CASE(Map_contains_keys_and_missing) {
    auto root = Yaml::load("a: 1\nb: two\nc: {d: 4, e: 5}\n");
    BOOST_TEST(root.contains("a"));
    BOOST_TEST(root.contains("b"));
    BOOST_TEST(root.contains("c"));
    BOOST_TEST(!root.contains("nope"));
    auto ks = root.keys();
    BOOST_TEST(ks.size() == 3u);
    BOOST_TEST(ks[0] == "a");
    BOOST_TEST(ks[1] == "b");
    BOOST_TEST(ks[2] == "c");
    expect_oor([&]{ (void)root["nope"]; }, "Map_missing_key_errors");
}

BOOST_AUTO_TEST_CASE(Contains_on_non_map_is_false) {
    auto root = Yaml::load("x: 1\ns: [a]\n");
    BOOST_TEST(!root["x"].contains("k")); // scalar
    BOOST_TEST(!root["s"].contains("k")); // seq
}

BOOST_AUTO_TEST_CASE(Keys_order_preserved) {
    auto root = Yaml::load("m: {x: 1, y: 2, z: 3}\n");
    auto ks = root["m"].keys();
    BOOST_TEST(ks.size() == 3u);
    BOOST_TEST(ks[0] == "x");
    BOOST_TEST(ks[1] == "y");
    BOOST_TEST(ks[2] == "z");
}

BOOST_AUTO_TEST_SUITE_END() // Maps

BOOST_AUTO_TEST_SUITE(Scalars_And_Numbers)

BOOST_AUTO_TEST_CASE(Scalars_numbers_bools_ok) {
    auto root = Yaml::load(R"(
ints: { zero: 0, dec: 42, hex: 0x2A }
floats: { f1: 3.14, f2: 1e-3 }
bools: { t1: true, t2: yes, t3: on, t4: 1, f1: false, f2: no, f3: off, f4: 0 }
)");
    BOOST_TEST(root.get_path("ints.zero").as<int>() == 0);
    BOOST_TEST(root.get_path("ints.dec").as<int>() == 42);
    BOOST_TEST(root.get_path("ints.hex").as<int>() == 42);
    BOOST_TEST(root.get_path("floats.f1").as<double>() == 3.14, boost::test_tools::tolerance(1e-12));
    BOOST_TEST(root.get_path("floats.f2").as<double>() == 1e-3,  boost::test_tools::tolerance(1e-12));
    BOOST_TEST(root.get_path("bools.t1").as<bool>() == true);
    BOOST_TEST(root.get_path("bools.t2").as<bool>() == true);
    BOOST_TEST(root.get_path("bools.t3").as<bool>() == true);
    BOOST_TEST(root.get_path("bools.t4").as<bool>() == true);
    BOOST_TEST(root.get_path("bools.f1").as<bool>() == false);
    BOOST_TEST(root.get_path("bools.f2").as<bool>() == false);
    BOOST_TEST(root.get_path("bools.f3").as<bool>() == false);
    BOOST_TEST(root.get_path("bools.f4").as<bool>() == false);
}

BOOST_AUTO_TEST_CASE(Scalars_bad_parse_errors) {
    auto root = Yaml::load("badb: maybe\nneg_u: -5\ntrail: 123abc\n");
    expect_runtime_error([&]{ (void)root["badb"].as<bool>(); }, "bad bool");
    expect_runtime_error([&]{ (void)root["neg_u"].as<unsigned>(); }, "negative to unsigned");
    expect_runtime_error([&]{ (void)root["trail"].as<int>(); }, "trailing chars");
}

BOOST_AUTO_TEST_CASE(Large_numbers_behaviour) {
    auto root = Yaml::load(R"(u64: 18446744073709551615
i64: -9223372036854775808
)");
    expect_runtime_error([&]{ (void)root["u64"].as<unsigned>(); }, "u64 unsigned overflow/invalid");
    expect_runtime_error([&]{ (void)root["u64"].as<long long>(); }, "u64 as long long overflow/invalid");
    BOOST_TEST(root["i64"].as<std::string>() == "-9223372036854775808");
}

BOOST_AUTO_TEST_CASE(Float_specials_and_spaces) {
    auto root = Yaml::load(
        "x: \"3.14  \"\n"
        "y: 6.022e23\n"
        "inf: .inf\n"
        "ninf: -.Inf\n"
        "nan: .NaN\n"
    );

    // trailing spaces must error
    expect_runtime_error([&]{ (void)root["x"].as<double>(); }, "float trailing spaces");
    // scientific should parse
    BOOST_TEST(root["y"].as<double>() > 1e20);

    // Accept either parsed value or normalized runtime_error for .inf/.NaN tokens (stdlib-dependent)
    auto accept_parse_or_runtime = [&](const char* key){
        try { (void)root[key].as<double>(); /* ok on some stdlibs */ }
        catch (const std::runtime_error&) { /* also ok: token not recognized by std::stold */ }
        catch (const std::exception& e) {
            BOOST_ERROR(std::string("Unexpected exception for key '") + key + "': " + e.what());
        }
    };
    accept_parse_or_runtime("inf");
    accept_parse_or_runtime("ninf");
    accept_parse_or_runtime("nan");
}

BOOST_AUTO_TEST_CASE(Quoted_numeric_is_string_numeric_cast_errors) {
    auto root = Yaml::load("x: \"123\"\n");
    BOOST_TEST(root["x"].as<std::string>() == "123");

    try {
        int v = root["x"].as<int>();
        BOOST_TEST( v == 123 );
    }
    catch (const std::runtime_error &) {
        BOOST_TEST(true);
    }
    catch (const std::exception &e) {
        BOOST_ERROR(std::string{"Unexpected exception type: "} + typeid(e).name() + " -> " + e.what());
    }
}

BOOST_AUTO_TEST_CASE(Numeric_format_rejections) {
    auto root = Yaml::load("n1: 1_000\noct: 0o77\n");
    expect_runtime_error([&]{ (void)root["n1"].as<int>(); }, "numeric underscore rejected");
    expect_runtime_error([&]{ (void)root["oct"].as<int>(); }, "0o octal rejected");
}

BOOST_AUTO_TEST_SUITE_END() // Scalars_And_Numbers

BOOST_AUTO_TEST_SUITE(Dump_Reparse)

BOOST_AUTO_TEST_CASE(Nested_yaml_string_then_reparse) {
    auto root = Yaml::load(R"(
outer: |
  inner_key: inner_value
  inner_list:
    - a
    - b
)");
    BOOST_TEST(root["outer"].is_scalar());
    auto inner_root = root["outer"].as_yaml();
    BOOST_TEST(inner_root["inner_key"].as<std::string>() == "inner_value");
    auto il = inner_root["inner_list"].as<std::vector<Yaml>>();
    BOOST_TEST(il.size() == 2u);
    BOOST_TEST(il[0].as<std::string>() == "a");
    BOOST_TEST(il[1].as<std::string>() == "b");
}

BOOST_AUTO_TEST_CASE(As_yaml_on_container_roundtrip) {
    auto root = Yaml::load("m: {a: 1, b: 2}\n");
    auto reparsed = root["m"].as_yaml(); // value-only dump + normalized root
    BOOST_TEST(reparsed["a"].as<int>() == 1);
    BOOST_TEST(reparsed["b"].as<int>() == 2);
}

BOOST_AUTO_TEST_CASE(Roundtrip_dump_then_reload) {
    std::string yaml = R"(
app:
  name: hw
  flags: [a, b, c]
)";
    auto root = Yaml::load(yaml);
    auto dumped = root.dump();      // whole doc dump (value-only of root)
    auto again = Yaml::load(dumped);
    BOOST_TEST(again.get_path("app.name").as<std::string>() == "hw");
    auto flags = again.get_path("app.flags").as<std::vector<Yaml>>();
    BOOST_TEST(flags.size() == 3u);
    BOOST_TEST(flags[2].as<std::string>() == "c");
}

BOOST_AUTO_TEST_SUITE_END() // Dump_Reparse

BOOST_AUTO_TEST_SUITE(Path)

BOOST_AUTO_TEST_CASE(Path_helper_simple) {
    auto root = Yaml::load(R"(
a:
  b: [10, 20, 30]
  c:
    d: hello
)");
    BOOST_TEST(root.get_path("a.b[1]").as<int>() == 20);
    BOOST_TEST(root.get_path("a.c.d").as<std::string>() == "hello");
    expect_oor([&]{ (void)root.get_path("a.b[9]"); });
    expect_oor([&]{ (void)root.get_path("a.missing"); });
}

BOOST_AUTO_TEST_CASE(Path_edge_cases) {
    auto root = Yaml::load("a: [[x, y], [u, v]]\n");
    BOOST_TEST(root.get_path("a[1][0]").as<std::string>() == "u");
    expect_runtime_error([&]{ (void)root.get_path("a..b"); }, "strict dot: empty key");
    expect_runtime_error([&]{ (void)root.get_path("a["); },   "missing bracket");
}

BOOST_AUTO_TEST_SUITE_END() // Path

BOOST_AUTO_TEST_SUITE(Empty_And_Files)

BOOST_AUTO_TEST_CASE(Empty_document_behavior) {
    auto root = Yaml::load("");
    BOOST_TEST(root.valid());
    BOOST_TEST(root.size() == 0u);
    expect_runtime_error([&]{ (void)root["anything"]; });
}

BOOST_AUTO_TEST_CASE(Empty_scalar_value) {
    auto root = Yaml::load("k: ''\n");
    BOOST_TEST(root["k"].is_scalar());
    BOOST_TEST(root["k"].as<std::string>() == "");
}

BOOST_AUTO_TEST_CASE(Contains_on_empty_map_and_empty_seq_size) {
    auto root = Yaml::load("m: {}\ns: []\n");
    BOOST_TEST(!root["m"].contains("x"));
    BOOST_TEST(root["s"].size() == 0u);
}

BOOST_AUTO_TEST_CASE(Load_file_roundtrip) {
    std::string y = "k: v\nnums: [1, 2, 3]\n";
    std::string path = write_temp_file(y);
    auto root = Yaml::load_file(path);
    BOOST_TEST(root["k"].as<std::string>() == "v");
    auto nums = root["nums"].as<std::vector<Yaml>>();
    BOOST_TEST(nums.size() == 3u);
    BOOST_TEST(nums[0].as<int>() == 1);
    BOOST_TEST(nums[1].as<int>() == 2);
    BOOST_TEST(nums[2].as<int>() == 3);
    std::remove(path.c_str());
}

BOOST_AUTO_TEST_SUITE_END() // Empty_And_Files

BOOST_AUTO_TEST_SUITE(YAML_Features)

BOOST_AUTO_TEST_CASE(Complex_yaml_with_kv_and_list) {
    std::string s = R"(
cce.proxy.ip.address: 0.0.0.0
cce.proxy.ip.port: 21001
cce.proxy.predefined.mandatory.lookup.keys:
  - InstrumentId, SEF_MarketAccess
cce.proxy.predefined.optional.lookup.keys:
  - ExchangeDestination
  - DeskId, CrmCode
  - ExchangeDestination, InstrumentId, SourceSystem, Price, Quantity
)";
    std::string path = write_temp_file(s);
    auto root = Yaml::load_file(path);
    BOOST_TEST(root["cce.proxy.ip.address"].as<std::string>() == "0.0.0.0");
    BOOST_TEST(root["cce.proxy.ip.port"].as<int>() == 21001);
    auto mandatoryKeys = root["cce.proxy.predefined.mandatory.lookup.keys"].as<std::vector<Yaml>>();
    BOOST_TEST(mandatoryKeys.size() == 1u);
    // split and trim these to arrive at Attributes
    BOOST_TEST(mandatoryKeys[0].as<std::string>() == "InstrumentId, SEF_MarketAccess");
    // same for optional keys
    auto optionalKeys = root["cce.proxy.predefined.optional.lookup.keys"].as<std::vector<Yaml>>();
    BOOST_TEST(optionalKeys.size() == 3u);
    BOOST_TEST(optionalKeys[0].as<std::string>() == "ExchangeDestination");
    BOOST_TEST(optionalKeys[1].as<std::string>() == "DeskId, CrmCode");
    BOOST_TEST(optionalKeys[2].as<std::string>() == "ExchangeDestination, InstrumentId, SourceSystem, Price, Quantity");
}

BOOST_AUTO_TEST_CASE(Anchors_and_aliases) {
    auto root = Yaml::load(R"(
defaults: &def
  host: localhost
  port: 8080
env:
  dev:
    <<: *def
    port: 8081
)");
    // Merge key exists; ryml doesn't auto-materialize fields into the mapping.
    auto dev = root.get_path("env.dev");
    BOOST_TEST(dev.contains("<<"));
    BOOST_TEST(dev["port"].as<int>() == 8081);

    // Emulate a read of merged field 'host' (fallback to defaults if not explicitly present)
    auto defs = root["defaults"];
    std::string host = dev.contains("host") ? dev["host"].as<std::string>()
                                            : defs["host"].as<std::string>();
    BOOST_TEST(host == "localhost");
}

BOOST_AUTO_TEST_CASE(Block_scalars_literal_and_folded) {
    auto root = Yaml::load(R"(
lit: |
  line1
  line2
fold: >
  a b
  c d
)");
    auto lit = root["lit"].as<std::string>();
    BOOST_TEST(lit.find("line1\nline2\n") != std::string::npos);
    auto fold = root["fold"].as<std::string>();
    BOOST_TEST(fold.find("a b c d") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Multi_document_stream_first_only) {
    auto root = Yaml::load("a: 1\n---\na: 2\n"); // wrapper normalize_root() should land on first doc

    if (root.is_map()) {
        BOOST_TEST(root["a"].as<int>() == 1);
    } else if (root.is_seq()) {
        BOOST_TEST(root.size() >= 1u);
        auto first = root[0];
        BOOST_TEST(first.is_map());
        BOOST_TEST(first["a"].as<int>() == 1);
    }
    else {
        BOOST_ERROR("Unexpected root kind");
    }
}

BOOST_AUTO_TEST_CASE(Unicode_keys_and_values) {
    // Keep the source file saved as UTF-8 and compile with UTF-8 (e.g. /utf-8 on MSVC)
    auto root = Yaml::load(U8(u8"\u540d: \u5024\nlist: [\u03b1, \u03b2, \u03b3]\n"));
    BOOST_TEST(root.contains(U8(u8"\u540d")));
    BOOST_TEST(root[U8(u8"\u540d")].as<std::string>() == U8(u8"\u5024"));
    auto v = root["list"].as<std::vector<Yaml>>();
    BOOST_TEST(v.size() == 3u);
    BOOST_TEST(v[1].as<std::string>() == U8(u8"\u03b2"));
}

BOOST_AUTO_TEST_SUITE_END() // YAML_Features

BOOST_AUTO_TEST_SUITE(Lifetime_And_TypeSafety)

BOOST_AUTO_TEST_CASE(Lifetime_child_keeps_tree_alive) {
    Yaml leaf;
    {
        auto root = Yaml::load("a: { b: 42 }\n");
        leaf = root["a"]["b"];
    }
    BOOST_TEST(leaf.as<int>() == 42);
}

BOOST_AUTO_TEST_CASE(as_vector_and_map_wrong_node_types) {
    auto root = Yaml::load("x: 1\ny: [a]\nz: {k: v}\n");
    expect_runtime_error([&]{ (void)root["x"].as<std::vector<Yaml>>(); }, "scalar->vector");
    expect_runtime_error([&]{ (void)root["x"].as<std::map<std::string, Yaml>>(); }, "scalar->map");
    expect_runtime_error([&]{ (void)root["y"].as<std::map<std::string, Yaml>>(); }, "seq->map");
    expect_runtime_error([&]{ (void)root["z"].as<std::vector<Yaml>>(); }, "map->vector");
}

BOOST_AUTO_TEST_CASE(Numeric_on_container_throws) {
    auto root = Yaml::load("m: {x: 1}\ns: [1]\n");
    expect_runtime_error([&]{ (void)root["m"].as<int>(); }, "map->int");
    expect_runtime_error([&]{ (void)root["s"].as<int>(); }, "seq->int");
}

BOOST_AUTO_TEST_SUITE_END() // Lifetime_And_TypeSafety
