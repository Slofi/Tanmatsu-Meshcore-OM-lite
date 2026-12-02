// SPDX-License-Identifier: MIT
// S533 round R (R6): the byte counter's decision. ARMED: the 20-byte warning edge, the exact 6-part boundary
// (73 repeats -> "6 msgs", 74 -> "too long") and OM's three sentences.
#include <stdio.h>
#include <string.h>

#include <string>

#include "msg_counter.h"
#include "msg_limits.h"

namespace {

int g_checks   = 0;
int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failures++;                                                  \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

#define CHECK_STR(got, want)                                                          \
    do {                                                                              \
        g_checks++;                                                                   \
        if (strcmp((got), (want)) != 0) {                                             \
            g_failures++;                                                             \
            printf("FAIL %s:%d  got \"%s\" want \"%s\"\n", __FILE__, __LINE__, (got), \
                   (want));                                                           \
        }                                                                             \
    } while (0)

void counterCase(const char* text, size_t limit, const char* want, om::mc::CounterTone tone, int parts,
                 bool too_long) {
    const om::mc::MessageCounter c = om::mc::messageCounter(text, limit);
    CHECK_STR(c.text, want);
    CHECK(c.tone == tone);
    CHECK(c.parts == parts);
    CHECK(c.too_long == too_long);
    g_checks++;
    if (strcmp(c.text, want) != 0 || c.tone != tone || c.parts != parts || c.too_long != too_long) {
        ++g_failures;
        printf("FAIL counter got \"%s\" tone=%d parts=%d too_long=%d, want \"%s\" tone=%d parts=%d too_long=%d\n",
               c.text, (int)c.tone, c.parts, (int)c.too_long, want, (int)tone, parts, (int)too_long);
    }
}

std::string repeat(const char* s, int n) {
    std::string out;
    for (int i = 0; i < n; ++i) out += s;
    return out;
}

}  // namespace

int main() {
    using om::mc::CounterTone;

    // Fits one part: the bytes LEFT. 21 is the last dim value; 20 is the first warning value.
    counterCase("", 148, "148", CounterTone::Dim, 1, false);
    counterCase("abc", 148, "145", CounterTone::Dim, 1, false);
    counterCase(repeat("x", 127).c_str(), 148, "21", CounterTone::Dim, 1, false);
    counterCase(repeat("x", 128).c_str(), 148, "20", CounterTone::Warn, 1, false);   // ARMED edge
    counterCase(repeat("x", 148).c_str(), 148, "0", CounterTone::Warn, 1, false);

    // Over the limit: the splitter's count, warning.
    counterCase(repeat("x", 149).c_str(), 148, "2 msgs", CounterTone::Warn, 2, false);
    counterCase(repeat("abcdefghij ", 73).c_str(), 148, "6 msgs", CounterTone::Warn, 6, false);  // ARMED max
    counterCase(repeat("abcdefghij ", 74).c_str(), 148, "too long", CounterTone::Danger, -1, true);  // ARMED +1

    // The real channel and DM limits: a 31-byte node name gives 117 on a channel; DM is 158.
    counterCase(repeat("z", 118).c_str(), om::mc::channelPartLimit(31), "2 msgs", CounterTone::Warn, 2, false);
    counterCase(repeat("z", 117).c_str(), om::mc::channelPartLimit(31), "0", CounterTone::Warn, 1, false);
    counterCase(repeat("z", 159).c_str(), om::mc::dmPartLimit(), "2 msgs", CounterTone::Warn, 2, false);

    // Golden vector D's own text at the DM limit is OverMesh's 3-part case.
    std::string d = repeat("\xC4\x8C" "estitke, \xC5\xA1" "ef! \xC5\xBD" "abe ska\xC4\x8D" "ejo \xC4\x8D"
                           "ez potok \xF0\x9F\x90" "\xB8 in ribe plavajo. ",
                           6);
    d.pop_back();   // the vector has no trailing space
    counterCase(d.c_str(), om::mc::dmPartLimit(), "3 msgs", CounterTone::Warn, 3, false);

    printf("test_msg_counter: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
