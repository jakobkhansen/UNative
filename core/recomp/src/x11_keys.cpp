// x11_keys.cpp -- keysyms for X keycodes (Linux evdev code + 8), US layout.

#include "rt_x11.h"

namespace {
struct Key { unsigned evdev; uint32_t plain, shifted; };

constexpr Key kKeys[] = {
    {1, 0xff1b, 0xff1b},                                   // Escape
    {2, '1', '!'}, {3, '2', '@'}, {4, '3', '#'}, {5, '4', '$'}, {6, '5', '%'},
    {7, '6', '^'}, {8, '7', '&'}, {9, '8', '*'}, {10, '9', '('}, {11, '0', ')'},
    {12, '-', '_'}, {13, '=', '+'}, {14, 0xff08, 0xff08}, {15, 0xff09, 0xfe20},
    {16, 'q', 'Q'}, {17, 'w', 'W'}, {18, 'e', 'E'}, {19, 'r', 'R'}, {20, 't', 'T'},
    {21, 'y', 'Y'}, {22, 'u', 'U'}, {23, 'i', 'I'}, {24, 'o', 'O'}, {25, 'p', 'P'},
    {26, '[', '{'}, {27, ']', '}'}, {28, 0xff0d, 0xff0d}, {29, 0xffe3, 0xffe3},
    {30, 'a', 'A'}, {31, 's', 'S'}, {32, 'd', 'D'}, {33, 'f', 'F'}, {34, 'g', 'G'},
    {35, 'h', 'H'}, {36, 'j', 'J'}, {37, 'k', 'K'}, {38, 'l', 'L'}, {39, ';', ':'},
    {40, '\'', '"'}, {41, '`', '~'}, {42, 0xffe1, 0xffe1}, {43, '\\', '|'},
    {44, 'z', 'Z'}, {45, 'x', 'X'}, {46, 'c', 'C'}, {47, 'v', 'V'}, {48, 'b', 'B'},
    {49, 'n', 'N'}, {50, 'm', 'M'}, {51, ',', '<'}, {52, '.', '>'}, {53, '/', '?'},
    {54, 0xffe2, 0xffe2}, {56, 0xffe9, 0xffe9}, {57, ' ', ' '}, {58, 0xffe5, 0xffe5},
    {59, 0xffbe, 0xffbe}, {60, 0xffbf, 0xffbf}, {61, 0xffc0, 0xffc0}, {62, 0xffc1, 0xffc1},
    {63, 0xffc2, 0xffc2}, {64, 0xffc3, 0xffc3}, {65, 0xffc4, 0xffc4}, {66, 0xffc5, 0xffc5},
    {67, 0xffc6, 0xffc6}, {68, 0xffc7, 0xffc7}, {87, 0xffc8, 0xffc8}, {88, 0xffc9, 0xffc9},
    {97, 0xffe4, 0xffe4}, {100, 0xffea, 0xffea}, {102, 0xff50, 0xff50}, {103, 0xff52, 0xff52},
    {104, 0xff55, 0xff55}, {105, 0xff51, 0xff51}, {106, 0xff53, 0xff53}, {107, 0xff57, 0xff57},
    {108, 0xff54, 0xff54}, {109, 0xff56, 0xff56}, {110, 0xff63, 0xff63}, {111, 0xffff, 0xffff},
};
} // namespace

uint64_t x11_keysym_for(unsigned keycode, int level) {
    unsigned evdev = keycode - 8;
    for (const Key& k : kKeys)
        if (k.evdev == evdev) return level ? k.shifted : k.plain;
    return 0;
}
