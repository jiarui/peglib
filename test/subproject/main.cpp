// The program of the consumer project (test/subproject): one grammar, read
// through the headers the way a consumer reads them.
#include "peglib.h"

#include <cstdio>
#include <string>
#include <string_view>

namespace
{
struct PEG_GRAMMAR(NumList, void)
{
    RULE(number) { return +digit; };
    RULE(list) { return number >> *(',' >> number); };
    PEG_START(list);
};
} // namespace

int main()
{
    if (!NumList::parse_string(std::string_view{"1,23,456"})) {
        std::printf("consumer: the list did not parse\n");
        return 1;
    }
    std::printf("consumer: ok\n");
    return 0;
}
