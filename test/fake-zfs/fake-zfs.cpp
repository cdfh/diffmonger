// A fake `zfs`, for running diffmonger and its tests where ZFS is not
// available. CMake builds it as build/fake-zfs/zfs, never installed; put
// that directory first on PATH and set FAKEZFS to an empty directory, which
// holds the fake's state (state) and a log of every invocation (log).
// test/run-all.sh --fake does both. Faults are injected by test/fault-cmd,
// given as the driver's zfs-cmd. A pass against this fake is not proof of
// behaviour on real ZFS.
//
// It models only what diffmonger and the tests use: the datasets that exist
// (a dataset is in the state once created, snapshotted or received into;
// `destroy -R` removes it; a pool, and the parent of any dataset in the
// state, are taken to exist); the ordered snapshots of each, with their
// GUIDs; a content counter per dataset, standing for its data; send, full
// and incremental (`-i @base`; `-w`, raw, is accepted and not modelled);
// receive, `-F` on an incremental discarding the snapshots newer than its
// base (OpenZFS dmu_recv_end_check), a full receive refused without `-F`
// into an existing dataset (with it, replacing its snapshots); `rollback`,
// refused without `-r` when later snapshots exist (no clones); `get` of one
// snapshot's GUID (a bare dataset is reported as absent); and these forms
// of `list`:
//   list -H -o name <dataset>               the dataset itself, or fails if
//                                           absent
//   list -H -o name -d 1 <parent>           the parent (always) and its
//                                           children
//   list -H [-p] -t snapshot [-d 1] -o name|guid|name,guid <dataset>
//                                           its snapshots, or fails if absent
//
// A stream is one line, "FAKEZFS <snapshot> <guid> <content> <base guid,
// or ->", followed by random bytes: none, unless FAKEZFS_STREAM_MEAN is set,
// when their number is drawn uniformly from 0 to twice it, so that its mean
// is that many bytes (to exercise streams larger than a pipe buffer, say).
//
// The state is a text file: for each dataset, a line "dataset <name>
// <content>", then a line "snapshot <name> <guid> <content>" for each of
// its snapshots, oldest first. It is read at the start and, if the command
// changes it, written anew and renamed into place.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <ranges>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Snapshot
{
    std::string name;
    std::string guid;
    std::uint64_t content;
};

struct Dataset
{
    std::uint64_t content = 0;
    std::vector<Snapshot> snapshots;

    Snapshot const *find(std::string const &name) const
    {
        auto const s = std::ranges::find(snapshots, name, &Snapshot::name);
        return s == snapshots.end() ? nullptr : &*s;
    }
};

std::filesystem::path root;
std::map<std::string, Dataset> datasets;

[[noreturn]] void die(std::string const &message)
{
    std::cerr << "fakezfs: " << message << '\n';
    std::exit(1);
}

void load()
{
    std::ifstream in(root / "state");
    std::string kind, name;
    Dataset *dataset = nullptr;
    while (in >> kind >> name)
        if (kind == "dataset")
        {
            dataset = &datasets[name];
            in >> dataset->content;
        } else
        {
            Snapshot s{name, {}, 0};
            in >> s.guid >> s.content;
            dataset->snapshots.push_back(s);
        }
}

void save()
{
    auto const temporary = root / "state.new";
    {
        std::ofstream out(temporary);
        for (auto const &[name, d]: datasets)
        {
            out << "dataset " << name << ' ' << d.content << '\n';
            for (auto const &s: d.snapshots)
                out << "snapshot " << s.name << ' ' << s.guid << ' ' << s.content << '\n';
        }
        if (!out.flush())
            die("cannot write " + temporary.native());
    }
    std::filesystem::rename(temporary, root / "state");
}

/** "dataset@snapshot", split at the @. */
std::pair<std::string, std::string> split(std::string const &target)
{
    auto const at = target.find('@');
    if (at == std::string::npos)
        die("not a snapshot: " + target);
    return {target.substr(0, at), target.substr(at + 1)};
}

bool has(std::vector<std::string> const &args, std::string const &option)
{
    return std::ranges::find(args, option) != args.end();
}

std::mt19937_64 &generator()
{
    static std::mt19937_64 generator{std::random_device{}()};
    return generator;
}

void list(std::vector<std::string> const &a)
{
    std::map<std::string, std::string> options;
    for (std::size_t i = 1; i + 1 < a.size();)
        if (a[i] == "-d" || a[i] == "-t" || a[i] == "-o")
        {
            options[a[i]] = a[i + 1];
            i += 2;
        } else if (a[i] == "-H" || a[i] == "-p")
            i++;
        else
            die("unsupported list option " + a[i]);
    auto const option = [&](std::string const &o) {
        return options.contains(o) ? options.at(o) : std::string{};
    };
    std::string const &d = a.back();
    std::string const columns = options.contains("-o") ? options.at("-o") : "name";

    if (option("-t") == "snapshot")
    {
        if (!datasets.contains(d))
            die("cannot open '" + d + "': dataset does not exist");
        if (columns != "name" && columns != "guid" && columns != "name,guid")
            die("unsupported list columns " + columns);
        for (auto const &s: datasets[d].snapshots)
        {
            if (columns != "guid")
                std::cout << d << '@' << s.name << (columns == "name" ? "" : "\t");
            if (columns != "name")
                std::cout << s.guid;
            std::cout << '\n';
        }
    } else if (!options.contains("-t") && !options.contains("-d") && columns == "name")
    {
        bool const exists = datasets.contains(d) || !d.contains('/')
            || std::ranges::any_of(datasets | std::views::keys,
                                   [&](auto const &c) { return c.starts_with(d + "/"); });
        if (!exists)
            die("cannot open '" + d + "': dataset does not exist");
        std::cout << d << '\n';
    } else if (!options.contains("-t") && option("-d") == "1" && columns == "name")
    {
        std::cout << d << '\n';
        for (auto const &c: datasets | std::views::keys)
            if (c.starts_with(d + "/") && !c.substr(d.size() + 1).contains('/'))
                std::cout << c << '\n';
    } else
        die("unsupported list");
}

void send(std::vector<std::string> const &a)
{
    auto const [d, s] = split(a.back());
    Snapshot const *const e = datasets[d].find(s);
    if (!e)
        die("no such snap");
    std::string base = "-";
    if (auto const i = std::ranges::find(a, "-i"); i != a.end() && i + 1 != a.end())
    {
        Snapshot const *const b = datasets[d].find(i[1].substr(1));
        if (!b)
            die("no base");
        base = b->guid;
    }
    std::cout << "FAKEZFS " << s << ' ' << e->guid << ' ' << e->content << ' ' << base << '\n';
    if (char const *const mean = std::getenv("FAKEZFS_STREAM_MEAN"))
    {
        auto n = std::uniform_int_distribution<std::uint64_t>(0, 2*std::stoull(mean))(generator());
        std::uniform_int_distribution<int> byte(0, 255);
        while (n--)
            std::cout.put(static_cast<char>(byte(generator())));
    }
}

void receive(std::vector<std::string> const &a)
{
    std::string const data(std::istreambuf_iterator<char>(std::cin), {});
    std::istringstream header(data.substr(0, data.find('\n')));
    std::string magic, name, guid, base;
    std::uint64_t content;
    if (!(header >> magic >> name >> guid >> content >> base) || magic != "FAKEZFS")
        die("invalid backup stream (" + std::to_string(data.size()) + " bytes)");

    auto const [d, s] = split(a.back());
    bool const existed = datasets.contains(d);
    Dataset &ds = datasets[d];
    if (base == "-")
    {
        if (existed && !has(a, "-F"))
            die("destination '" + d + "' exists");
        ds.snapshots.clear();
    } else
    {
        auto const i = std::ranges::find(ds.snapshots, base, &Snapshot::guid);
        if (i == ds.snapshots.end())
            die("incremental source does not exist");
        if (i + 1 != ds.snapshots.end() && !has(a, "-F"))
            die("most recent snapshot does not match");
        ds.snapshots.erase(i + 1, ds.snapshots.end());
    }
    if (ds.find(s))
        die("snapshot exists");
    ds.snapshots.push_back({s, guid, content});
    ds.content = content;
}

} // namespace

int main(int const argc, char **const argv)
{
    std::vector<std::string> const a(argv + 1, argv + argc);
    char const *const fakezfs = std::getenv("FAKEZFS");
    if (!fakezfs)
        die("FAKEZFS is not set");
    if (a.empty())
        die("no command");
    root = fakezfs;
    {
        std::ofstream log(root / "log", std::ios::app);
        for (auto const &arg: a)
            log << arg << (&arg == &a.back() ? "\n" : " ");
    }
    load();
    std::string const &verb = a[0];

    if (verb == "--version")
        std::cout << "fake\n";
    else if (verb == "list")
        list(a);
    else if (verb == "get")
    {
        if (!a.back().contains('@'))
            return 1;
        auto const [d, s] = split(a.back());
        Snapshot const *const e = datasets[d].find(s);
        if (!e)
            die("dataset does not exist");
        std::cout << e->guid << '\n';
    } else if (verb == "send")
        send(a);
    else
    {
        if (verb == "create")
        {
            if (datasets.contains(a.back()))
                die("dataset already exists");
            datasets[a.back()];
        } else if (verb == "destroy" && a.size() == 3 && a[1] == "-R")
            datasets.erase(a[2]);
        else if (verb == "destroy")
        {
            auto const [d, s] = split(a[1]);
            if (!datasets[d].find(s))
                die("no such snapshot");
            std::erase_if(datasets[d].snapshots, [&](auto const &e) { return e.name == s; });
        } else if (verb == "snapshot")
        {
            auto const [d, s] = split(a[1]);
            Dataset &ds = datasets[d];
            if (ds.find(s))
                die("dataset already exists");
            ds.content++;
            ds.snapshots.push_back(
                {s, std::to_string(std::uniform_int_distribution<std::uint64_t>(
                        1, std::uint64_t{1} << 63)(generator())),
                 ds.content});
        } else if (verb == "rollback")
        {
            auto const [d, s] = split(a.back());
            Dataset &ds = datasets[d];
            auto const i = std::ranges::find(ds.snapshots, s, &Snapshot::name);
            if (i == ds.snapshots.end())
                die("dataset does not exist");
            if (i + 1 != ds.snapshots.end() && !has(a, "-r"))
                die("more recent snapshots exist; use -r");
            ds.content = i->content;
            ds.snapshots.erase(i + 1, ds.snapshots.end());
        } else if (verb == "receive")
            receive(a);
        else
        {
            std::string all;
            for (auto const &arg: a)
                all += (all.empty() ? "" : " ") + arg;
            die("unsupported " + all);
        }
        save();
    }
    std::cout.flush();
    return std::cout ? 0 : 1;
}
