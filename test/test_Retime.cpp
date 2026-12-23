#include "Helpers.hpp"
#include <pocolog_cpp/LogFile.hpp>
#include <pocolog_cpp/Retime.hpp>
#include <pocolog_cpp/Write.hpp>

#include <cstring>
#include <fstream>

using namespace pocolog_cpp;
using namespace std;

namespace {
    const char* REGISTRY = R"(<?xml version="1.0"?>
<typelib>
  <numeric name="/int64_t" category="sint" size="8"/>
  <numeric name="/int32_t" category="sint" size="4"/>
  <compound name="/base/Time" size="8">
    <field name="microseconds" type="/int64_t" offset="0"/>
  </compound>
  <compound name="/test/Sample" size="16">
    <field name="time" type="/base/Time" offset="0"/>
    <field name="value" type="/int32_t" offset="8"/>
  </compound>
  <compound name="/test/LateTime" size="16">
    <field name="value" type="/int32_t" offset="0"/>
    <field name="time" type="/base/Time" offset="8"/>
  </compound>
</typelib>
)";

    base::Time us(int64_t value) { return base::Time::fromMicroseconds(value); }

    struct Sample { int stream; int64_t write_us; int64_t own_us; };

    void writeSample(Output& out, Sample const& s, string const& type) {
        uint8_t payload[16] = {};
        if (type == "/test/LateTime")
            memcpy(payload + 8, &s.own_us, 8);
        else
            memcpy(payload, &s.own_us, 8);
        uint32_t size = (type == "/int32_t") ? 4 : 16;
        // logical time 7: retime() must leave it as it is
        out.writeSample(s.stream, us(s.write_us), us(7), payload, size);
    }

    /** Stream 0 /test/Sample, normal delay 1 ms, samples 5-9 written in a burst 2 s late;
     *  stream 1 /int32_t; stream 2 /test/Sample whose own time goes back once;
     *  stream 3 /test/LateTime, 'time' not at offset 0 */
    string makeLog(string const& path) {
        ofstream file(path, ios::binary);
        Output out(file);   // writes the prologue
        vector<string> types = {"/test/Sample", "/int32_t", "/test/Sample", "/test/LateTime"};
        for (int i = 0; i < 4; ++i)
            out.writeStreamDeclaration(i, DataStreamType, "s" + to_string(i), types[i], REGISTRY, {});
        int64_t t0 = 1000000000000000;
        for (int i = 0; i < 20; ++i) {
            int64_t own = t0 + i * 10000;
            int64_t write = (i >= 5 && i < 10) ? t0 + 9 * 10000 + 2000000 + i : own + 1000;
            writeSample(out, {0, write, own}, types[0]);
            writeSample(out, {1, own + 500, 0}, types[1]);
            int64_t own2 = (i == 10) ? own - 50000 : own;
            writeSample(out, {2, own + 3000, own2}, types[2]);
            writeSample(out, {3, own + 4000, own}, types[3]);
        }
        return path;
    }

    vector<vector<int64_t>> writeTimes(string const& path) {
        LogFile logfile(path, false);
        vector<vector<int64_t>> result(4);
        while (auto sample = logfile.readNextSample()) {
            auto& [index, time, value] = *sample;
            result[index].push_back(time.toMicroseconds());
        }
        logfile.removeAllIndexes();
        return result;
    }

    string slurp(string const& path) {
        ifstream f(path, ios::binary);
        return string(istreambuf_iterator<char>(f), {});
    }
}

struct RetimeTest : public helpers::Test {
    string in = (filesystem::temp_directory_path() / "pocolog_retime_in.0.log").string();
    string out = (filesystem::temp_directory_path() / "pocolog_retime_out.0.log").string();
    ~RetimeTest() { filesystem::remove(in); filesystem::remove(out); }
};

TEST_F(RetimeTest, it_puts_a_burst_back_to_the_own_time_plus_the_normal_delay) {
    makeLog(in);
    auto report = retime(in, out, RetimeOptions());
    auto before = writeTimes(in), after = writeTimes(out);
    int64_t t0 = 1000000000000000;
    for (int i = 0; i < 20; ++i)
        ASSERT_EQ(t0 + i * 10000 + 1000, after[0][i]) << i;
    ASSERT_EQ(1000, report.streams[0].delay_us);
    ASSERT_TRUE(report.streams[0].retimed);
    ASSERT_EQ(before[1], after[1]);   // no time field
    ASSERT_EQ(before[2], after[2]);   // own time goes back
    ASSERT_EQ("own time goes back", report.streams[2].reason);
    ASSERT_EQ(before[3], after[3]);   // time field not at offset 0
    ASSERT_FALSE(report.streams[3].has_time_field);
}

TEST_F(RetimeTest, it_changes_nothing_but_the_write_times) {
    makeLog(in);
    retime(in, out, RetimeOptions());
    string a = slurp(in), b = slurp(out);
    ASSERT_EQ(a.size(), b.size());
    size_t differing = 0;
    for (size_t i = 0; i < a.size(); ++i)
        differing += (a[i] != b[i]);
    // 20 samples of stream 0, at most 8 bytes of write time each
    ASSERT_GT(differing, 0u);
    ASSERT_LE(differing, 20u * 8);
}

TEST_F(RetimeTest, it_clamps_a_stream_whose_own_time_goes_back_if_asked) {
    makeLog(in);
    RetimeOptions options;
    options.clamp = true;
    auto report = retime(in, out, options);
    auto after = writeTimes(out);
    ASSERT_TRUE(report.streams[2].retimed);
    ASSERT_EQ(1u, report.streams[2].clamped);
    ASSERT_TRUE(is_sorted(after[2].begin(), after[2].end()));
}

TEST_F(RetimeTest, it_retimes_only_the_named_streams) {
    makeLog(in);
    RetimeOptions options;
    options.streams = {"s2"};
    options.clamp = true;
    auto report = retime(in, out, options);
    ASSERT_FALSE(report.streams[0].retimed);
    ASSERT_TRUE(report.streams[2].retimed);
    ASSERT_THROW(retime(in, out, RetimeOptions{{"nope"}}), std::runtime_error);
}
