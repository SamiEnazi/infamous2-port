/* Host test of char_steps.h: g++ -std=c++17 -O1 char_steps_test.cpp && run. Exit 0 = good. */
#include "../char_steps.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <vector>

using namespace game;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s (case %d)\n", __LINE__, #x, n); return 1; } } while (0)

int main()
{
    StepRange r[kMostRanges];
    int n = -1;
    CHECK(splitBySteps(0, 0, 4, r) == 0);
    for (n = 0; n < 200000; n++) {
        const uint32_t people = 1 + rand() % (n % 5 ? 60 : 1024), wanted = rand() % 11, kinds = 1 + rand() % (n % 3 ? 4 : 40);
        std::vector<float> kind(kinds), s(people);
        for (float& f : kind) f = rand() % 8 ? 0.25f * (float)rand() / RAND_MAX : 0.0f;
        for (float& f : s) f = kind[rand() % kinds];
        std::sort(s.begin(), s.end());
        uint32_t different = 1;
        for (uint32_t i = 1, from = 0; i < people; i++) if (s[i] - s[from] >= 1e-4f) { different++; from = i; }
        const uint32_t k = splitBySteps(s.data(), people, wanted, r);
        CHECK(k >= 1 && k <= kMostRanges && k <= people);
        CHECK(k >= std::min<uint32_t>(different, kMostRanges));
        CHECK(k <= std::max<uint32_t>(wanted, std::min<uint32_t>(different, kMostRanges)));
        uint32_t next = 0;
        for (uint32_t i = 0; i < k; i++) {
            CHECK(r[i].first == next && r[i].count > 0);
            next += r[i].count;
            CHECK(r[i].step >= s[r[i].first] - 1e-4f && r[i].step <= s[next - 1] + 1e-4f);      /* within its people's own steps */
            if (different <= kMostRanges) for (uint32_t p = r[i].first; p < next; p++) CHECK(fabsf(s[p] - r[i].step) < 1.1e-4f);
        }
        CHECK(next == people);
    }
    puts("char_steps: ok");
    return 0;
}
