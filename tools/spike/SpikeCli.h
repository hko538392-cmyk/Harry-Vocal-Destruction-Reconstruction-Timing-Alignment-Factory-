#pragma once

#include <iosfwd>
#include <string>
#include <vector>

namespace hvda::spike
{
/// The hvda_spike command line as a function: `args` excludes the program name; JSON/usage go to
/// `out`, diagnostics to `err`. Returns the process exit code (0 ok, 2 usage, 1 runtime failure).
int runSpike(const std::vector<std::string>& args, std::ostream& out, std::ostream& err);
} // namespace hvda::spike
