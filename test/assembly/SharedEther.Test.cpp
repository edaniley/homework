#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

#include <hw/assembly/Context.hpp>
#include <hw/assembly/Ether.hpp>
#include <hw/assembly/Attributes.hpp>
#include <hw/type/TypeList.hpp>

#define BOOST_TEST_MODULE SharedEther
#include <boost/test/included/unit_test.hpp>

namespace fs = std::filesystem;
namespace la = hw::assembly;

namespace {

struct Msg { int64_t value; };
struct OtherMsg { int64_t value; };
using MsgList = hw::type::type_list<Msg>;
using SharedTestEther = la::Ether<"SharedTestEther", MsgList>;
using OtherSharedEther = la::Ether<"OtherSharedEther", MsgList>;

struct TempPath {
    TempPath() : path(fs::temp_directory_path() / ("hw-ether-" + std::to_string(::getpid()) + ".bin")) {
        fs::remove(path);
    }
    ~TempPath() { fs::remove(path); }
    fs::path path;
};

void configure(la::Context & ctx, const std::string & name, const TempPath & file, const char * reset = nullptr) {
    ctx.setAttribute(name, la::attribute::SHARED_ETHER_PATH, file.path.string());
    if (reset) {
        ctx.setAttribute(name, la::attribute::SHARED_ETHER_RESET, reset);
    }
}

// first field of EtherHdr is the sequence number of the last allocated message
int64_t storedSeqno(const TempPath & file) {
    std::ifstream in(file.path, std::ios::binary);
    int64_t seqno = -1;
    in.read(reinterpret_cast<char *>(&seqno), sizeof(seqno));
    return seqno;
}

void publish(SharedTestEther & ether, int64_t value) {
    SharedTestEther::Cursor cursor(ether);
    cursor.commitMsg(cursor.allocMsg<Msg>(Msg{value}));
}

}

BOOST_AUTO_TEST_CASE(missing_path_setting_throws) {
    la::Context ctx("test");
    SharedTestEther ether(16);
    BOOST_CHECK_THROW(ether.initialize(ctx), std::invalid_argument);

    // setting for another ether does not count
    TempPath file;
    configure(ctx, "OtherSharedEther", file);
    BOOST_CHECK_THROW(ether.initialize(ctx), std::invalid_argument);
    BOOST_CHECK(!fs::exists(file.path));
}

BOOST_AUTO_TEST_CASE(empty_path_setting_throws) {
    la::Context ctx("test");
    ctx.setAttribute("SharedTestEther", la::attribute::SHARED_ETHER_PATH, "");
    SharedTestEther ether(16);
    BOOST_CHECK_THROW(ether.initialize(ctx), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(new_file_is_created_and_initialized_without_reset_setting) {
    TempPath file;
    la::Context ctx("test");
    configure(ctx, "SharedTestEther", file);

    SharedTestEther ether(16);
    BOOST_REQUIRE_NO_THROW(ether.initialize(ctx));
    BOOST_CHECK_EQUAL(fs::file_size(file.path), SharedTestEther::requiredMemSize(16));
    publish(ether, 1);
}

BOOST_AUTO_TEST_CASE(existing_content_is_kept_by_default_and_cleared_on_reset) {
    TempPath file;
    la::Context ctx("test");
    configure(ctx, "SharedTestEther", file);

    {
        SharedTestEther ether(16);
        ether.initialize(ctx);
        publish(ether, 1);
        publish(ether, 2);
    }
    BOOST_CHECK_EQUAL(storedSeqno(file), 2);
    {
        // reset defaults to false
        SharedTestEther ether(16);
        ether.initialize(ctx);
    }
    BOOST_CHECK_EQUAL(storedSeqno(file), 2);
    {
        configure(ctx, "SharedTestEther", file, "false");
        SharedTestEther ether(16);
        ether.initialize(ctx);
    }
    BOOST_CHECK_EQUAL(storedSeqno(file), 2);

    configure(ctx, "SharedTestEther", file, "true");
    SharedTestEther ether(16);
    BOOST_REQUIRE_NO_THROW(ether.initialize(ctx));
    BOOST_CHECK_EQUAL(storedSeqno(file), 0);
}

BOOST_AUTO_TEST_CASE(wrong_size_file_without_reset_throws_and_reset_fixes_it) {
    TempPath file;
    la::Context ctx("test");
    configure(ctx, "SharedTestEther", file);
    { std::ofstream(file.path) << "short"; }

    SharedTestEther ether(16);
    BOOST_CHECK_THROW(ether.initialize(ctx), std::runtime_error);

    configure(ctx, "SharedTestEther", file, "true");
    SharedTestEther resetEther(16);
    BOOST_REQUIRE_NO_THROW(resetEther.initialize(ctx));
    BOOST_CHECK_EQUAL(fs::file_size(file.path), SharedTestEther::requiredMemSize(16));
}

BOOST_AUTO_TEST_CASE(signature_mismatch_on_foreign_content_is_detected) {
    TempPath file;
    la::Context ctx("test");
    configure(ctx, "SharedTestEther", file);
    { SharedTestEther ether(16); ether.initialize(ctx); }

    // same name and size, different message list
    using ForeignEther = la::Ether<"SharedTestEther", hw::type::type_list<OtherMsg>>;
    static_assert(ForeignEther::requiredMemSize(16) == SharedTestEther::requiredMemSize(16));
    ForeignEther foreign(16);
    BOOST_CHECK_THROW(foreign.initialize(ctx), std::invalid_argument);

    // reset overrides it
    configure(ctx, "SharedTestEther", file, "true");
    ForeignEther resetEther(16);
    BOOST_CHECK_NO_THROW(resetEther.initialize(ctx));
}
