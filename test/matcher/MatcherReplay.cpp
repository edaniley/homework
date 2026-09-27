// MatcherReplay: command line harness for the matching engine.
//
//   MatcherReplay [--symbol S] [--stp cancel_newest|cancel_oldest|cancel_both]
//                 [--snapshot none|top|depth] [input.jsonl]
//
// Reads JSON Lines commands from the file (or stdin) and writes events / query results /
// errors as JSON Lines to stdout. See JsonCodec.hpp for the command format.
#include <fstream>
#include <iostream>
#include <string>
#include <boost/json/src.hpp>
#include "Replay.hpp"

using namespace hw::matcher;

namespace {

int usage(const char * prog) {
  std::cerr << "usage: " << prog
            << " [--symbol S] [--stp cancel_newest|cancel_oldest|cancel_both]"
               " [--snapshot none|top|depth] [input.jsonl]\n";
  return 2;
}

}

int main(int argc, char ** argv) {
  json::ReplayOptions options;
  std::string inputPath;

  try {
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      auto value = [&]() -> std::string {
        if (i + 1 >= argc) throw json::ParseError("missing value for " + arg);
        return argv[++i];
      };
      if      (arg == "--symbol")   options.engine.symbol = value();
      else if (arg == "--stp")      options.engine.selfTradePolicy = json::parseStp(value());
      else if (arg == "--snapshot") options.snapshot = json::parseSnapshot(value());
      else if (arg == "-h" || arg == "--help") return usage(argv[0]);
      else if (!arg.empty() && arg[0] == '-') throw json::ParseError("unknown option " + arg);
      else if (inputPath.empty()) inputPath = arg;
      else throw json::ParseError("more than one input file given");
    }
  }
  catch (const json::ParseError & e) {
    std::cerr << e.what() << '\n';
    return usage(argv[0]);
  }

  std::ifstream file;
  if (!inputPath.empty()) {
    file.open(inputPath);
    if (!file) {
      std::cerr << "cannot open " << inputPath << '\n';
      return 1;
    }
  }

  std::ios::sync_with_stdio(false);
  json::Replay replay(options, std::cout);
  const json::ReplayStats stats = replay.run(inputPath.empty() ? std::cin : file);
  std::cout.flush();
  std::cerr << "lines=" << stats.lines << " commands=" << stats.commands << " errors=" << stats.errors << '\n';
  return 0;
}
