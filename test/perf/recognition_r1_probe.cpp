// R1 compile-scale and clang-tidy probe: includes only <peglib/parse.h> and
// <peglib/context.h> (never <peglib.h>, direct.h or capture.h). Compiles in
// three modes via RECOGNITION_R1_PROBE_MODE:
//   1: drop  -- G::recognize(ctx) and G::recognize(rule, ctx) entry points
//   2: build -- detail::rec::recognize_into_table<..., Build=true> on many
//               rules, for char input and token input
//   3: both  -- Build and Drop entry points plus ParseResult / G::parse
//               declaration type checks (no linking, OBJECT target or /c).
// Also serves as the translation unit analyzed by VS-bundled clang-tidy so
// instantiated R1 templates are checked with the repository .clang-tidy.
#include <cstddef>
#include <optional>
#include <type_traits>

#include <peglib/context.h>
#include <peglib/parse.h>

#ifndef RECOGNITION_R1_PROBE_MODE
#define RECOGNITION_R1_PROBE_MODE 3
#endif

namespace recognition_r1_probe
{

using CharCtx = peg::Context<char, void, peg::diag_none>;

struct Tok
{
    int id = 0;
};

using TokenCtx = peg::Context<Tok, void, peg::diag_none>;

struct ProbeGrammar : peg::recognition_grammar<ProbeGrammar>
{
    RULE(num) { return tok(digit); };
    RULE(ident) { return +alpha >> *alnum; };
    RULE(scalars)
    {
        return (rng('a', 'z') | set("xyz") | pred([](char c) { return c == '_'; }) | any) >> eof;
    };
    RULE(lines) { return (eol | eps | lit("\r\n") | lit("\n")) >> eof; };
    RULE(toklits) { return (tok_lit("if") | tok_lit("else")) >> eof; };
    RULE(quad) { return tok(ch('a')) >> tok(ch('b')) >> eof; };
    RULE(matchers)
    {
        return matcher([](CharCtx& c, peg::Span sp) -> std::optional<peg::Span> {
                   if (c.input_size() - sp.start >= 2 && c.at(sp.start) == 'm') {
                       return peg::Span{sp.start, sp.start + 2};
                   }
                   return std::nullopt;
               }) >>
               eof;
    };
    RULE(ctrl)
    {
        return (commit(ch('x') >> cut >> ch('y')) | attempt(ch('a') >> ch('b')) |
                (ch('q') >> -ch('r'))) >>
               eof;
    };
    RULE(lookahead) { return &ch('a') >> !ch('b') >> ch('a') >> eof; };
    RULE(counted) { return (std::size_t{2} * ch('a') >> -ch('b') >> *digit) >> eof; };
    RULE(lexed) { return lexeme(num >> num) >> num >> eof; };
    RULE(term) { return num | (ch('(') >> sum >> ch(')')); };
    RULE(sum) { return term >> *(ch('+') >> term); };
    RULE(list) { return num >> *(ch(',') >> num); };
    RULE(list_plus) { return num >> +(lexeme(ch(',')) >> num); };
    RULE(pshared) { return num | ident; };
    RULE(factored)
    {
        return (pshared >> ch('a') >> ch('1')) | (pshared >> ch('b') >> ch('2')) |
               (pshared >> ch('c')) | (lit("other") >> num);
    };
    RULE(choice8)
    {
        return (ch('a') >> num) | (ch('b') >> num) | (ch('c') >> num) | (ch('d') >> num) |
               (ch('e') >> num) | (ch('f') >> num) | (ch('g') >> num) | (ident >> num);
    };
    RULE(kw) { return (lit("alpha") | lit("beta") | lit("gamma") | lit("delta")) >> eof; };
    RULE(root_mix)
    {
        return (factored >> eof) | (choice8 >> eof) | (sum >> eof) | (list >> eof) |
               (counted >> eof) | (lookahead >> eof) | (ctrl >> eof);
    };
    PEG_START(root_mix);
};

struct TokenChain : peg::recognition_grammar<TokenChain>
{
    RULE(tnum) { return tok(tok_is<Tok, int>{1}); };
    RULE(tbase)
    {
        return tnum | (peg::tok_is<Tok, int>{'('} >> tadd >> peg::tok_is<Tok, int>{')'});
    };
    RULE(tadd) { return tmul >> *(peg::tok_is<Tok, int>{40} >> tmul); };
    RULE(tmul) { return tbase >> *(peg::tok_is<Tok, int>{42} >> tbase); };
    RULE(tpow) { return tmul >> -(peg::tok_is<Tok, int>{94} >> tpow); };
    PEG_START(tadd);
};

struct ValueChain : peg::recognition_grammar<ValueChain>
{
    RULE(tnum) { return tok(tok_is<Tok, int>{1}); };
    RULE(tbase)
    {
        return tnum | (peg::tok(tok_is<Tok, int>{'('}) >> tadd >> peg::tok_is<Tok, int>{')'});
    };
    RULE(tmul) { return tbase >> *(peg::tok(peg::tok_is<Tok, int>{42}) >> tbase); };
    RULE(tadd)
    {
        return tmul >>
               *((peg::tok(peg::tok_is<Tok, int>{40}) | peg::tok(peg::tok_is<Tok, int>{45})) >>
                 tmul);
    };
    PEG_START(tadd);
};

static_assert(!peg::detail::rec::rec_may_left_recurse<ProbeGrammar, ProbeGrammar::sum_tag>());

template<class Tag, bool Build>
int run_char_rule(CharCtx& ctx)
{
    peg::RecognitionTable table;
    const bool ok =
        peg::detail::rec::recognize_into_table<ProbeGrammar, Tag, CharCtx, Build>(ctx, table);
    return ok ? (table.root_ref().is_nil() ? 1 : 2) : 0;
}

template<class G, class Tag>
int run_token_build(TokenCtx& ctx)
{
    peg::RecognitionTable table;
    const bool ok = peg::detail::rec::recognize_into_table<G, Tag, TokenCtx, true>(ctx, table);
    return ok ? 1 : 0;
}

#if RECOGNITION_R1_PROBE_MODE == 1

int probe_drop_only(CharCtx& ctx)
{
    int score = 0;
    score += ProbeGrammar::recognize(ctx) ? 1 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::root_mix, ctx) ? 2 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::factored, ctx) ? 4 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::choice8, ctx) ? 8 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::sum, ctx) ? 16 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::list_plus, ctx) ? 32 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::ctrl, ctx) ? 64 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::matchers, ctx) ? 128 : 0;
    return score;
}

int recognition_r1_probe_entry(CharCtx& ctx, TokenCtx&)
{
    return probe_drop_only(ctx);
}

#elif RECOGNITION_R1_PROBE_MODE == 2

int probe_build_only(CharCtx& ctx, TokenCtx& tctx)
{
    int score = 0;
    score += run_char_rule<ProbeGrammar::root_mix_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::factored_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::choice8_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::kw_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::scalars_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::toklits_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::quad_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::matchers_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::ctrl_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::lexed_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::list_plus_tag, true>(ctx);
    score += run_token_build<TokenChain, TokenChain::tadd_tag>(tctx);
    score += run_token_build<TokenChain, TokenChain::tmul_tag>(tctx);
    score += run_token_build<TokenChain, TokenChain::tpow_tag>(tctx);
    score += run_token_build<ValueChain, ValueChain::tadd_tag>(tctx);
    return score;
}

int recognition_r1_probe_entry(CharCtx& ctx, TokenCtx& tctx)
{
    return probe_build_only(ctx, tctx);
}

#else

int probe_both(CharCtx& ctx, TokenCtx& tctx)
{
    int score = 0;
    score += ProbeGrammar::recognize(ctx) ? 1 : 0;
    score += ProbeGrammar::recognize(ProbeGrammar::factored, ctx) ? 2 : 0;
    score += run_char_rule<ProbeGrammar::root_mix_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::factored_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::list_tag, true>(ctx);
    score += run_char_rule<ProbeGrammar::sum_tag, false>(ctx);
    score += run_char_rule<ProbeGrammar::ctrl_tag, true>(ctx);
    score += run_token_build<TokenChain, TokenChain::tadd_tag>(tctx);
    score += run_token_build<ValueChain, ValueChain::tadd_tag>(tctx);

    using Parsed = decltype(ProbeGrammar::parse(ctx));
    static_assert(
        std::is_same_v<Parsed,
                       peg::ParseResult<ProbeGrammar, ProbeGrammar::root_mix_tag, CharCtx>>);
    static_assert(std::is_same_v<decltype(ProbeGrammar::parse(ProbeGrammar::list, ctx)),
                                 peg::ParseResult<ProbeGrammar, ProbeGrammar::list_tag, CharCtx>>);
    return score;
}

int recognition_r1_probe_entry(CharCtx& ctx, TokenCtx& tctx)
{
    return probe_both(ctx, tctx);
}

#endif

} // namespace recognition_r1_probe
