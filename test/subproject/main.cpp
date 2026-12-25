// The program of the consumer project (test/subproject): one grammar, read
// through the headers the way a consumer reads them.
#include <cstdio>
#include <string>

#include <peglib.h>

namespace
{
struct PEG_GRAMMAR(NumList)
{
    RULE(number) { return +digit; };
    RULE(list) { return number >> *(ch(',') >> number); };
    PEG_START(list);
};
} // namespace

int main()
{
    std::string input = "1,23,456";
    peg::Context ctx{input};
    if (!NumList::recognize(ctx) || ctx.mark() != input.size()) {
        std::printf("consumer: the list did not parse\n");
        return 1;
    }
    std::printf("consumer: ok\n");
    return 0;
}
