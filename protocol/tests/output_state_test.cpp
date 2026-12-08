// The console's output reports merged into what it has set (spec §8.5). MIT License.
#include <cstddef>
#include <cstdint>

#include "ds5e/output_state.hpp"
#include "test.hpp"

using ds5e::OutputState;

namespace {

struct Report {
    uint8_t bytes[DS5E_OUTPUT_REPORT_SIZE] = {0x02};
};

const uint8_t kZeros[DS5E_OUTPUT_REPORT_SIZE] = {};

}  // namespace

TEST(output_state_takes_whole_output_reports_only)
{
    OutputState out;
    CHECK(out.empty());
    Report r;
    r.bytes[2] = 0x04;
    r.bytes[45] = 0x10;
    CHECK(!out.merge(r.bytes, sizeof r.bytes - 1));
    r.bytes[0] = 0x31;  // not the USB output report
    CHECK(!out.merge(r.bytes, sizeof r.bytes));
    CHECK(out.empty());
    CHECK_BYTES(out.bytes(), kZeros, sizeof kZeros);

    r.bytes[0] = 0x02;
    CHECK(out.merge(r.bytes, sizeof r.bytes));  // the first report is the state
    CHECK(!out.empty());
    CHECK_BYTES(out.bytes(), r.bytes, sizeof r.bytes);
    CHECK(!out.merge(r.bytes, sizeof r.bytes));  // the same again changes nothing
}

TEST(output_state_keeps_the_parts_a_report_does_not_name)
{
    OutputState out;
    Report light;  // mute LED, lightbar, player LEDs, lightbar setup
    light.bytes[2] = 0x01 | 0x04 | 0x10;
    light.bytes[39] = 0x02;
    light.bytes[9] = 1;
    light.bytes[42] = 0x02;
    light.bytes[44] = 0x0A;
    light.bytes[45] = 0x11;
    light.bytes[46] = 0x22;
    light.bytes[47] = 0x33;
    light.bytes[3] = 0x77;  // motors the flags do not name
    CHECK(out.merge(light.bytes, sizeof light.bytes));

    Report rumble;  // compatible vibration with haptics select
    rumble.bytes[1] = 0x01 | 0x02;
    rumble.bytes[3] = 0x40;
    rumble.bytes[4] = 0xC0;
    rumble.bytes[45] = 0x99;  // a colour the flags do not name
    CHECK(out.merge(rumble.bytes, sizeof rumble.bytes));

    Report trigger;  // the right trigger's effect
    trigger.bytes[1] = 0x04;
    for (size_t i = 0; i < 11; ++i) trigger.bytes[11 + i] = static_cast<uint8_t>(0x21 + i);
    CHECK(out.merge(trigger.bytes, sizeof trigger.bytes));

    const uint8_t* s = out.bytes();
    CHECK_EQ(s[0], 0x02u);
    CHECK_EQ(s[1], 0x07u);   // vibration, haptics select, right trigger
    CHECK_EQ(s[2], 0x15u);   // mute LED, lightbar, player LEDs
    CHECK_EQ(s[39], 0x02u);  // lightbar setup
    CHECK(s[3] == 0x40 && s[4] == 0xC0);
    CHECK(s[9] == 1 && s[42] == 0x02 && s[44] == 0x0A);
    CHECK(s[45] == 0x11 && s[46] == 0x22 && s[47] == 0x33);
    CHECK(s[11] == 0x21 && s[21] == 0x2B);
    CHECK_EQ(s[22], 0u);  // the left trigger was never named
}

TEST(output_state_the_newest_report_that_names_a_part_wins)
{
    OutputState out;
    Report a;  // vibration with haptics select
    a.bytes[1] = 0x01 | 0x02;
    a.bytes[3] = 0x10;
    a.bytes[4] = 0x20;
    out.merge(a.bytes, sizeof a.bytes);
    Report b;  // newer firmware's vibration flag, without haptics select
    b.bytes[39] = 0x04;
    b.bytes[3] = 0x30;
    b.bytes[4] = 0x40;
    out.merge(b.bytes, sizeof b.bytes);
    CHECK(out.bytes()[3] == 0x30 && out.bytes()[4] == 0x40);
    CHECK_EQ(out.bytes()[1] & 0x03, 0);  // the motors' flags are b's
    CHECK_EQ(out.bytes()[39] & 0x04, 0x04);

    Report c;  // the lightbar, and haptics select without vibration: the motors keep b's flags
    c.bytes[1] = 0x02;
    c.bytes[2] = 0x04;
    c.bytes[45] = 0xFF;
    out.merge(c.bytes, sizeof c.bytes);
    CHECK_EQ(out.bytes()[1] & 0x03, 0);
    CHECK_EQ(out.bytes()[39] & 0x04, 0x04);
    CHECK(out.bytes()[3] == 0x30 && out.bytes()[45] == 0xFF);
}

TEST(output_state_other_bytes_are_the_newest_reports)
{
    OutputState out;
    Report a;
    a.bytes[2] = 0x04 | 0x08;  // the lightbar, and release LEDs (an action, not a part)
    a.bytes[5] = 0x55;         // a byte outside the parts
    a.bytes[45] = 0x10;
    out.merge(a.bytes, sizeof a.bytes);
    CHECK(out.bytes()[2] == 0x0C && out.bytes()[5] == 0x55);
    Report b;
    b.bytes[1] = 0x01;
    out.merge(b.bytes, sizeof b.bytes);
    CHECK_EQ(out.bytes()[2], 0x04u);  // the lightbar's flag stays, release LEDs goes
    CHECK_EQ(out.bytes()[5], 0u);
    CHECK_EQ(out.bytes()[45], 0x10u);
}

TEST(output_state_parts_are_the_specs)
{
    // Spec §8.5: the flag byte and bit that name a part, its first byte and its length.
    static const struct {
        size_t  flag_byte;
        uint8_t bit;
        size_t  first;
        size_t  count;
    } kParts[] = {
        {1, 0x01, 3, 2},  {39, 0x04, 3, 2}, {1, 0x04, 11, 11}, {1, 0x08, 22, 11}, {2, 0x01, 9, 1},
        {2, 0x02, 10, 1}, {2, 0x04, 45, 3}, {2, 0x10, 44, 1},  {39, 0x02, 42, 1},
    };
    for (const auto& p : kParts) {
        OutputState out;
        Report named;
        named.bytes[p.flag_byte] = p.bit;
        for (size_t i = 0; i < p.count; ++i) named.bytes[p.first + i] = static_cast<uint8_t>(0xA0 + i);
        out.merge(named.bytes, sizeof named.bytes);
        Report other;  // names nothing; every byte but the flags set
        for (size_t i = 3; i < sizeof other.bytes; ++i) {
            if (i != 39) other.bytes[i] = 0xEE;
        }
        out.merge(other.bytes, sizeof other.bytes);
        for (size_t i = 0; i < p.count; ++i) CHECK_EQ(out.bytes()[p.first + i], static_cast<uint8_t>(0xA0 + i));
        CHECK_EQ(out.bytes()[p.flag_byte] & p.bit, p.bit);
        for (size_t i = 3; i < sizeof other.bytes; ++i) {
            if (i == 39 || (i >= p.first && i < p.first + p.count)) continue;
            CHECK_EQ(out.bytes()[i], 0xEEu);
        }
    }
}

TEST(output_state_clear_forgets_everything)
{
    OutputState out;
    Report a;
    a.bytes[2] = 0x04;
    a.bytes[45] = 0x10;
    out.merge(a.bytes, sizeof a.bytes);
    out.clear();
    CHECK(out.empty());
    CHECK_BYTES(out.bytes(), kZeros, sizeof kZeros);
    Report b;  // nothing from before the clear comes back
    b.bytes[1] = 0x01;
    CHECK(out.merge(b.bytes, sizeof b.bytes));
    CHECK_EQ(out.bytes()[2], 0u);
    CHECK_EQ(out.bytes()[45], 0u);
}
