// A small argparse-like command-line parser (sub-commands, groups, choices, unique-prefix long options).
#pragma once
#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "util.hpp"

namespace ig {

struct Args {
    std::map<std::string, std::vector<std::string>> values;
    std::set<std::string> flags;
    bool flag(const std::string& d) const { return flags.count(d) != 0; }
    bool has(const std::string& d) const { return values.count(d) && !values.at(d).empty(); }
    std::string get(const std::string& d, const std::string& dflt = "") const {
        auto it = values.find(d);
        return it == values.end() || it->second.empty() ? dflt : it->second.back();
    }
    int get_int(const std::string& d, int dflt) const {
        std::string v = get(d);
        if (v.empty()) return dflt;
        try {
            return std::stoi(v);
        } catch (...) {
            die("invalid int value: '" + v + "'");
        }
    }
    std::vector<std::string> list(const std::string& d) const {
        auto it = values.find(d);
        return it == values.end() ? std::vector<std::string>() : it->second;
    }
};

class Parser {
  public:
    enum Kind { Flag, Value, Append };
    struct Opt {
        std::vector<std::string> names;
        std::string dest;
        Kind kind;
        std::vector<std::string> choices;
        std::string dflt, help, metavar, group;
        bool required = false;
    };

    Parser(std::string prog, std::string desc = "") : prog_(std::move(prog)), desc_(std::move(desc)) {}

    Parser& group(const std::string& g) { group_ = g; return *this; }
    Parser& add(std::vector<std::string> names, Kind kind, const std::string& help = "", std::vector<std::string> choices = {},
                const std::string& dflt = "", const std::string& metavar = "", bool required = false) {
        Opt o;
        o.names = names;
        std::string longest = names.back();
        size_t k = 0;
        while (k < longest.size() && longest[k] == '-') ++k;
        o.dest = replace_all(longest.substr(k), "-", "_");
        o.kind = kind;
        o.choices = std::move(choices);
        o.dflt = dflt;
        o.help = help;
        o.metavar = metavar;
        o.group = group_;
        o.required = required;
        opts_.push_back(o);
        return *this;
    }
    Parser& positional(const std::string& name, const std::string& help = "") {
        positionals_.emplace_back(name, help);
        return *this;
    }
    Parser& remainder(const std::string& name, const std::string& help) {
        remainder_ = name;
        remainder_help_ = help;
        return *this;
    }

    [[noreturn]] void error(const std::string& msg) const {
        std::cout.flush();
        std::cerr << usage() << "\n" << prog_ << ": error: " << msg << "\n";
        std::exit(2);
    }

    std::string usage() const {
        std::string u = "usage: " + prog_ + " [-h]";
        for (auto& o : opts_) {
            std::string s = o.names.front();
            if (o.kind != Flag) s += " " + meta(o);
            u += o.required ? " " + s : " [" + s + "]";
        }
        for (auto& p : positionals_) u += " " + p.first;
        if (!remainder_.empty()) u += " ...";
        return u;
    }

    void help() const {
        std::cout << usage() << "\n";
        if (!desc_.empty()) std::cout << "\n" << desc_ << "\n";
        if (!positionals_.empty() || !remainder_.empty()) {
            std::cout << "\npositional arguments:\n";
            for (auto& p : positionals_) line(p.first, p.second);
            if (!remainder_.empty()) line(remainder_, remainder_help_);
        }
        std::string cur = "\x01";
        std::cout << "\noptions:\n";
        line("-h, --help", "show this help message and exit");
        for (auto& o : opts_) {
            if (o.group != cur) {
                if (!o.group.empty()) std::cout << "\n" << o.group << ":\n";
                cur = o.group;
            }
            std::string n;
            for (size_t i = 0; i < o.names.size(); ++i) {
                if (i) n += ", ";
                n += o.names[i];
                if (o.kind != Flag) n += " " + meta(o);
            }
            line(n, o.help);
        }
    }

    Args parse(const std::vector<std::string>& argv, size_t start) const {
        Args a;
        for (auto& o : opts_)
            if (!o.dflt.empty()) a.values[o.dest] = {o.dflt};
        std::set<std::string> given;
        size_t pos = 0;
        for (size_t i = start; i < argv.size(); ++i) {
            const std::string& t = argv[i];
            if (t == "-h" || t == "--help") {
                help();
                std::exit(0);
            }
            if (t == "--") {
                for (size_t j = i + 1; j < argv.size(); ++j) take_positional(a, argv[j], pos);
                break;
            }
            if (t.size() > 1 && t[0] == '-' && !(t.size() > 1 && std::isdigit((unsigned char)t[1]))) {
                std::string name = t, value;
                bool has_value = false;
                if (starts_with(t, "--")) {
                    size_t eq = t.find('=');
                    if (eq != std::string::npos) {
                        name = t.substr(0, eq);
                        value = t.substr(eq + 1);
                        has_value = true;
                    }
                }
                const Opt* o = find(name);
                if (!o && !starts_with(t, "--") && t.size() > 2) {   // -Bdir
                    o = find(t.substr(0, 2));
                    if (o && o->kind != Flag) {
                        value = t.substr(2);
                        has_value = true;
                    } else {
                        o = nullptr;
                    }
                }
                if (!o) {
                    if (!remainder_.empty() && pos >= positionals_.size()) {
                        for (size_t j = i; j < argv.size(); ++j) a.values[remainder_].push_back(argv[j]);
                        break;
                    }
                    error("unrecognized arguments: " + t);
                }
                if (o->kind == Flag) {
                    if (has_value) error("argument " + o->names.back() + ": ignored explicit argument '" + value + "'");
                    a.flags.insert(o->dest);
                } else {
                    if (!has_value) {
                        if (i + 1 >= argv.size()) error("argument " + join(o->names, "/") + ": expected one argument");
                        value = argv[++i];
                    }
                    if (!o->choices.empty() &&
                        std::find(o->choices.begin(), o->choices.end(), value) == o->choices.end()) {
                        std::vector<std::string> q;
                        for (auto& c : o->choices) q.push_back("'" + c + "'");
                        error("argument " + join(o->names, "/") + ": invalid choice: '" + value + "' (choose from " +
                              join(q, ", ") + ")");
                    }
                    if (o->kind == Append) {
                        if (!given.count(o->dest)) a.values[o->dest].clear();
                        a.values[o->dest].push_back(value);
                    } else {
                        a.values[o->dest] = {value};
                    }
                }
                given.insert(o->dest);
                continue;
            }
            if (pos >= positionals_.size() && !remainder_.empty()) {
                for (size_t j = i; j < argv.size(); ++j) a.values[remainder_].push_back(argv[j]);
                break;
            }
            take_positional(a, t, pos);
        }
        for (auto& o : opts_)
            if (o.required && !given.count(o.dest))
                error("the following arguments are required: " + join(o.names, "/"));
        if (pos < positionals_.size()) error("the following arguments are required: " + positionals_[pos].first);
        return a;
    }

  private:
    std::string meta(const Opt& o) const {
        if (!o.metavar.empty()) return o.metavar;
        if (!o.choices.empty()) return "{" + join(o.choices, ",") + "}";
        return upper(o.dest);
    }
    void line(const std::string& name, const std::string& help) const {
        std::string n = "  " + name;
        if (help.empty()) {
            std::cout << n << "\n";
            return;
        }
        if (n.size() < 24) std::cout << n << std::string(24 - n.size(), ' ') << help << "\n";
        else std::cout << n << "\n" << std::string(24, ' ') << help << "\n";
    }
    const Opt* find(const std::string& name) const {
        for (auto& o : opts_)
            for (auto& n : o.names)
                if (n == name) return &o;
        if (!starts_with(name, "--")) return nullptr;
        const Opt* hit = nullptr;   // unique prefix of a long option
        std::vector<std::string> amb;
        for (auto& o : opts_)
            for (auto& n : o.names)
                if (starts_with(n, "--") && starts_with(n, name)) {
                    if (hit != &o) amb.push_back(n);
                    hit = &o;
                }
        if (amb.size() > 1) error("ambiguous option: " + name + " could match " + join(amb, ", "));
        return hit;
    }
    void take_positional(Args& a, const std::string& v, size_t& pos) const {
        if (pos < positionals_.size()) a.values[positionals_[pos++].first] = {v};
        else if (!remainder_.empty()) a.values[remainder_].push_back(v);
        else error("unrecognized arguments: " + v);
    }

    std::string prog_, desc_, group_, remainder_, remainder_help_;
    std::vector<Opt> opts_;
    std::vector<std::pair<std::string, std::string>> positionals_;
};

}  // namespace ig
