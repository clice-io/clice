#pragma once

// A using-declaration at a header's global scope would reach every file
// including it: neither the action nor the quick fix puts one there.
namespace geo {
struct Point {};
}  // namespace geo

geo::§(qualified)Point origin;
§(corrected)Point corner;

namespace extra {
int count = 0;
}  // namespace extra

§(header_directive)using namespace extra;

int total = count;
