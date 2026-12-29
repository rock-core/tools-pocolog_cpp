#include "Retime.hpp"
#include "Format.hpp"

#include <typelib/pluginmanager.hh>
#include <typelib/registry.hh>
#include <typelib/typemodel.hh>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>

using namespace std;

namespace pocolog_cpp
{
namespace
{
    // Header fields are little endian (Format.hpp). Read and written with memcpy,
    // so this only works on a little endian host, which retime() checks.
    template <typename T> T readLE(char const* p)
    {
        T value;
        memcpy(&value, p, sizeof(T));
        return value;
    }

    template <typename T> void writeLE(char* p, T value)
    {
        memcpy(p, &value, sizeof(T));
    }

    bool hostIsLittleEndian()
    {
        uint16_t one = 1;
        return *reinterpret_cast<uint8_t*>(&one) == 1;
    }

    string readString(char const*& p, char const* end)
    {
        if (end - p < 4)
            throw runtime_error("truncated stream declaration");
        uint32_t size = readLE<uint32_t>(p);
        p += 4;
        if (static_cast<uint64_t>(end - p) < size)
            throw runtime_error("truncated stream declaration");
        string result(p, size);
        p += size;
        return result;
    }

    /** True if the type has a base::Time field 'time' at offset 0, so that the
     * first 8 bytes of a marshalled sample are its own time in microseconds */
    bool hasTimeAtZero(string const& type_name, string const& type_def)
    {
        if (type_def.empty())
            return false;
        try {
            istringstream stream(type_def);
            utilmm::config_set config;
            unique_ptr<Typelib::Registry> registry(
                Typelib::PluginManager::load("tlb", stream, config));
            Typelib::Type const* type = registry->get(type_name);
            auto compound = dynamic_cast<Typelib::Compound const*>(type);
            if (!compound)
                return false;
            Typelib::Field const* field = compound->getField("time");
            return field && field->getOffset() == 0 &&
                   field->getType().getName() == "/base/Time" &&
                   field->getType().getSize() == 8;
        }
        catch (std::exception const&) {
            return false;
        }
    }

    struct StreamData
    {
        RetimeStreamReport report;
        vector<int64_t> write_us;
        vector<int64_t> own_us;
    };

    int64_t toMicroseconds(uint32_t sec, uint32_t usec)
    {
        return static_cast<int64_t>(sec) * 1000000 + usec;
    }

    int64_t percentile(vector<int64_t> values, double p)
    {
        if (values.empty())
            return 0;
        size_t idx = min(values.size() - 1,
                         static_cast<size_t>(p / 100.0 * (values.size() - 1) + 0.5));
        nth_element(values.begin(), values.begin() + idx, values.end());
        return values[idx];
    }

    void openInput(ifstream& file, string const& path)
    {
        file.open(path, ios::binary);
        if (!file)
            throw runtime_error("cannot open " + path);
        Prologue prologue;
        file.read(reinterpret_cast<char*>(&prologue), sizeof(prologue));
        if (!file || string(prologue.magic, 7) != string(FORMAT_MAGIC, 7))
            throw runtime_error(path + " is not a pocolog file");
        if (prologue.flags & 1)
            throw runtime_error(path + ": big endian payloads are not supported");
    }
}

RetimeReport retime(string const& input, string const& output,
                    RetimeOptions const& options)
{
    if (!hostIsLittleEndian())
        throw runtime_error("retime() needs a little endian host");
    if (input == output)
        throw runtime_error("input and output must be different files");

    // Pass 1: declarations, write times and own times
    map<uint16_t, StreamData> streams;
    RetimeReport report;
    {
        ifstream in;
        openInput(in, input);
        vector<char> buffer;
        char head[BLOCK_HEADER_SIZE];
        char sample_head[SAMPLE_HEADER_SIZE];
        while (in.read(head, BLOCK_HEADER_SIZE))
        {
            uint8_t type = head[0];
            uint16_t idx = readLE<uint16_t>(head + 2);
            uint32_t size = readLE<uint32_t>(head + 4);
            streampos start = in.tellg();
            report.blocks++;
            if (type == StreamBlockType)
            {
                buffer.resize(size);
                if (!in.read(buffer.data(), size))
                    throw runtime_error("truncated stream declaration");
                if (size > 0 && buffer[0] == DataStreamType)
                {
                    char const* p = buffer.data() + 1;
                    char const* end = buffer.data() + size;
                    StreamData& data = streams[idx];
                    data = StreamData();
                    data.report.name = readString(p, end);
                    data.report.type_name = readString(p, end);
                    string type_def = (p < end) ? readString(p, end) : string();
                    data.report.has_time_field =
                        hasTimeAtZero(data.report.type_name, type_def);
                    data.report.selected = data.report.has_time_field &&
                        (options.streams.empty() ||
                         options.streams.count(data.report.name));
                }
            }
            else if (type == DataBlockType)
            {
                report.data_blocks++;
                if (size < SAMPLE_HEADER_SIZE ||
                    !in.read(sample_head, SAMPLE_HEADER_SIZE))
                    throw runtime_error("truncated sample block");
                auto it = streams.find(idx);
                if (it != streams.end())
                {
                    StreamData& data = it->second;
                    data.report.samples++;
                    int64_t write_us = toMicroseconds(
                        readLE<uint32_t>(sample_head), readLE<uint32_t>(sample_head + 4));
                    uint32_t data_size = readLE<uint32_t>(sample_head + 16);
                    uint8_t compressed = sample_head[20];
                    if (data.report.selected)
                    {
                        if (compressed)
                            data.report.compressed++;
                        else if (data_size < 8)
                            throw runtime_error(data.report.name + ": sample shorter than its time field");
                        int64_t own_us = 0;
                        if (!compressed)
                        {
                            char t[8];
                            if (!in.read(t, 8))
                                throw runtime_error("truncated sample");
                            own_us = readLE<int64_t>(t);
                        }
                        if (!data.own_us.empty() && own_us < data.own_us.back())
                            data.report.own_time_back_steps++;
                        data.write_us.push_back(write_us);
                        data.own_us.push_back(own_us);
                    }
                }
            }
            in.seekg(start + static_cast<streamoff>(size));
            if (!in)
                throw runtime_error("truncated block at the end of " + input);
        }
    }

    // Decide, per stream
    for (auto& entry : streams)
    {
        RetimeStreamReport& r = entry.second.report;
        if (!r.selected)
            continue;
        if (r.samples == 0)
            r.reason = "no samples";
        else if (r.compressed)
            r.reason = "compressed samples";
        else if (r.own_time_back_steps && !options.clamp)
            r.reason = "own time goes back";
        else
        {
            r.retimed = true;
            vector<int64_t> delays(entry.second.write_us.size());
            for (size_t i = 0; i < delays.size(); ++i)
                delays[i] = entry.second.write_us[i] - entry.second.own_us[i];
            r.delay_us = percentile(delays, options.delay_percentile);
        }
    }
    for (auto const& entry : options.streams)
    {
        bool found = any_of(streams.begin(), streams.end(),
            [&](auto const& s) { return s.second.report.name == entry; });
        if (!found)
            throw runtime_error("no stream named " + entry + " in " + input);
    }

    // Pass 2: copy, with the new write times
    {
        ifstream in;
        openInput(in, input);
        ofstream out(output, ios::binary | ios::trunc);
        if (!out)
            throw runtime_error("cannot open " + output);
        in.seekg(0);
        vector<char> buffer(sizeof(Prologue));
        in.read(buffer.data(), buffer.size());
        out.write(buffer.data(), buffer.size());

        map<uint16_t, size_t> next_sample;
        map<uint16_t, int64_t> last_new;
        map<uint16_t, vector<int64_t>> shifts;
        char head[BLOCK_HEADER_SIZE];
        while (in.read(head, BLOCK_HEADER_SIZE))
        {
            uint16_t idx = readLE<uint16_t>(head + 2);
            uint32_t size = readLE<uint32_t>(head + 4);
            buffer.resize(size);
            if (!in.read(buffer.data(), size))
                throw runtime_error("truncated block");
            if (head[0] == DataBlockType)
            {
                auto it = streams.find(idx);
                if (it != streams.end() && it->second.report.retimed)
                {
                    StreamData& data = it->second;
                    size_t i = next_sample[idx]++;
                    int64_t new_us = data.own_us[i] + data.report.delay_us;
                    auto last = last_new.find(idx);
                    if (last != last_new.end() && new_us < last->second)
                    {
                        new_us = last->second;
                        data.report.clamped++;
                    }
                    last_new[idx] = new_us;
                    shifts[idx].push_back(new_us - data.write_us[i]);
                    writeLE<uint32_t>(buffer.data(), static_cast<uint32_t>(new_us / 1000000));
                    writeLE<uint32_t>(buffer.data() + 4, static_cast<uint32_t>(new_us % 1000000));
                }
            }
            out.write(head, BLOCK_HEADER_SIZE);
            out.write(buffer.data(), size);
            if (!out)
                throw runtime_error("write error on " + output);
        }
        out.close();
        if (!out)
            throw runtime_error("write error on " + output);

        for (auto& entry : shifts)
        {
            RetimeStreamReport& r = streams[entry.first].report;
            auto& s = entry.second;
            r.shift_min_us = *min_element(s.begin(), s.end());
            r.shift_max_us = *max_element(s.begin(), s.end());
            r.shift_median_us = percentile(s, 50);
        }
    }

    for (auto& entry : streams)
        report.streams.push_back(entry.second.report);
    return report;
}
}
