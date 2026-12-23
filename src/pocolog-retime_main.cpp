// pocolog-retime: copy of a pocolog file in which the write time of every sample
// is its own time ('time' field) plus the stream's normal write delay. See Retime.hpp.
#include "Retime.hpp"

#include <boost/filesystem.hpp>
#include <boost/program_options.hpp>
#include <cstdio>
#include <iostream>

namespace po = boost::program_options;
using namespace std;

int main(int argc, char** argv)
{
    pocolog_cpp::RetimeOptions options;
    vector<string> streams;
    string input, output;
    bool force = false;

    po::options_description visible(
        "Usage: pocolog-retime [options] INPUT OUTPUT\n\n"
        "Copies the pocolog file INPUT to OUTPUT and sets the write time of every\n"
        "sample to its own time (its base::Time 'time' field) plus the stream's\n"
        "normal write delay. Use it when a logger wrote samples late, in bursts:\n"
        "a replay orders samples by their write time. Streams without a 'time'\n"
        "field, and streams whose own time goes back, keep their write times.\n"
        "Everything else is copied byte for byte.\n\nOptions");
    visible.add_options()
        ("help,h", "this help")
        ("stream,s", po::value(&streams),
         "retime only this stream (repeatable; default: every stream with a 'time' field)")
        ("percentile,p", po::value(&options.delay_percentile)->default_value(5),
         "percentile of (write time - own time) used as the normal write delay")
        ("clamp", po::bool_switch(&options.clamp),
         "also retime streams whose own time goes back, keeping their write times in order")
        ("force,f", po::bool_switch(&force), "overwrite OUTPUT");
    po::options_description hidden;
    hidden.add_options()
        ("input", po::value(&input)->required())
        ("output", po::value(&output)->required());
    po::options_description all;
    all.add(visible).add(hidden);
    po::positional_options_description positional;
    positional.add("input", 1).add("output", 1);

    po::variables_map vm;
    try {
        po::store(po::command_line_parser(argc, argv).options(all).positional(positional).run(), vm);
        if (vm.count("help")) {
            cout << visible << endl;
            return 0;
        }
        po::notify(vm);
    }
    catch (exception const& e) {
        cerr << e.what() << "\n" << visible << endl;
        return 1;
    }
    options.streams.insert(streams.begin(), streams.end());

    if (boost::filesystem::exists(output) && !force) {
        cerr << output << " exists, use --force to overwrite" << endl;
        return 1;
    }
    if (boost::filesystem::exists(output) && boost::filesystem::equivalent(input, output)) {
        cerr << "INPUT and OUTPUT are the same file" << endl;
        return 1;
    }

    pocolog_cpp::RetimeReport report;
    try {
        report = pocolog_cpp::retime(input, output, options);
    }
    catch (exception const& e) {
        cerr << "pocolog-retime: " << e.what() << endl;
        remove(output.c_str());
        return 1;
    }

    cout << "blocks: " << report.blocks << ", samples: " << report.data_blocks << "\n";
    printf("%-45s %8s %-8s %10s %12s %12s %12s %8s  %s\n", "stream", "samples", "retimed",
           "delay[ms]", "shift min[s]", "median[s]", "max[s]", "back", "note");
    for (auto const& r : report.streams) {
        string note = r.retimed ? (r.clamped ? to_string(r.clamped) + " clamped" : "")
                    : !r.has_time_field ? "no time field"
                    : !r.selected ? "not selected" : r.reason;
        printf("%-45s %8lu %-8s %10.1f %12.3f %12.3f %12.3f %8lu  %s\n",
               r.name.c_str(), (unsigned long)r.samples, r.retimed ? "yes" : "no",
               r.delay_us / 1e3, r.shift_min_us / 1e6, r.shift_median_us / 1e6,
               r.shift_max_us / 1e6, (unsigned long)r.own_time_back_steps, note.c_str());
    }
    return 0;
}
