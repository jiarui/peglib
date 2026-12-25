// expect: label_handle_missing
// PEG_LABEL before its rule, the same way.
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    PEG_LABEL(label_handle_missing, "a label");
    RULE(label_handle_missing) { return +digit; };
    PEG_START(label_handle_missing);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
