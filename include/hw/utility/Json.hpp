#pragma once

#include <string>
#include <fstream>
#include <sstream>

namespace hw::utility::json {

std::string removeComments(const std::string & input) {
  enum class State { Normal, InString, InStringEscape, Slash, LineComment, BlockComment, BlockCommentStar };
  State st = State::Normal;
  std::string out;
  out.reserve(input.size());

  for (char c : input) {
    switch (st) {
      case State::Normal:
        if (c == '"') { st = State::InString; out.push_back(c); }
        else if (c == '/') { st = State::Slash; }
        else { out.push_back(c); }
        break;

      case State::Slash:
        if (c == '/') { st = State::LineComment; }
        else if (c == '*') { st = State::BlockComment; }
        else { out.push_back('/'); out.push_back(c); st = State::Normal; }
        break;

      case State::LineComment:
        if (c == '\u005cn') { out.push_back('\u005cn'); st = State::Normal; }
        // else skip characters
        break;

      case State::BlockComment:
        if (c == '*') { st = State::BlockCommentStar; }
        // else keep skipping
        break;

      case State::BlockCommentStar:
        if (c == '/') { st = State::Normal; }
        else if (c != '*') { st = State::BlockComment; }
        // else stay in BlockCommentStar for consecutive '*'
        break;

      case State::InString:
        if (c == '\u005c\u005c') { st = State::InStringEscape; out.push_back(c); }
        else if (c == '"') { st = State::Normal; out.push_back(c); }
        else { out.push_back(c); }
        break;

      case State::InStringEscape:
        out.push_back(c);
        st = State::InString;
        break;
    }
  }
  // If we ended in Slash state, flush the '/'
  if (st == State::Slash) out.push_back('/');

  return out;
}

}
