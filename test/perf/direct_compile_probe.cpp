// S2 compile-scale probe. Compile three times with DIRECT_PROBE_MODE = 1, 2, 3:
//   1: instantiate only typed Build (parse_direct)
//   2: instantiate only Drop recognition (recognize_direct)
//   3: instantiate both on the same grammar and context type.
#include "peglib.h"

#include <optional>
#include <string>
#include <vector>

#ifndef DIRECT_PROBE_MODE
#define DIRECT_PROBE_MODE 3
#endif

struct PEG_GRAMMAR(ProbeValue, long long)
{
    RULE(number, long long) { return lexeme(+tok(digit)); };
    ACT(number) = [](peg::Span, std::vector<char> digits) -> long long {
        long long n = 0;
        for (char c : digits)
            n = n * 10 + (c - '0');
        return n;
    };
    RULE(name, long long) { return alpha >> *alnum; };
    ACT(name) = [](peg::Span) -> long long { return 1; };
    RULE(paren, long long) { return ch('(') >> expr >> ch(')'); };
    RULE(neg, long long) { return ch('-') >> factor; };
    ACT(neg) = [](long long v) -> long long { return -v; };
    RULE(factor, long long) { return number | paren | neg | name; };
    RULE(addop, char) { return peg::tok('+') | peg::tok('-'); };
    RULE(mulop, char) { return peg::tok('*') | peg::tok('/'); };
    RULE(term, long long) { return factor >> *(mulop >> factor); };
    ACT(term) = [](long long first, std::vector<std::tuple<char, long long>> rest) -> long long {
        for (const auto& item : rest)
            first *= std::get<1>(item);
        return first;
    };
    RULE(expr, long long) { return term >> *(addop >> term); };
    ACT(expr) = [](long long first, std::vector<std::tuple<char, long long>> rest) -> long long {
        for (const auto& item : rest)
            first += (std::get<0>(item) == '+' ? 1 : -1) * std::get<1>(item);
        return first;
    };
    RULE(list, std::vector<long long>) { return expr >> *(ch(',') >> expr); };
    ACT(list) = [](long long first, std::vector<long long> rest) -> std::vector<long long> {
        rest.insert(rest.begin(), first);
        return rest;
    };
    RULE(root, long long) { return list >> ch(';') >> expr >> eof; };
    ACT(root) = [](std::vector<long long> items, long long last) -> long long {
        return static_cast<long long>(items.size()) + last;
    };
    PEG_START(root);
};

int run_probe(peg::Context<char>& ctx)
{
#if DIRECT_PROBE_MODE == 1
    auto r = ProbeValue::parse_direct(ctx);
    return r ? static_cast<int>(*r & 1) : -1;
#elif DIRECT_PROBE_MODE == 2
    return ProbeValue::recognize_direct(ctx) ? 1 : 0;
#else
    auto r = ProbeValue::parse_direct(ctx);
    const bool k = ProbeValue::recognize_direct(ctx);
    return (r ? 1 : 0) + (k ? 1 : 0);
#endif
}
