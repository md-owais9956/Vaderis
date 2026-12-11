#include "database/glob.hpp"
#include "test_framework.hpp"

using vaderis::globMatch;

TEST(glob_literal_and_star) {
    CHECK(globMatch("*", ""));
    CHECK(globMatch("*", "anything"));
    CHECK(globMatch("language", "language"));
    CHECK(!globMatch("language", "languages"));
    CHECK(globMatch("user:*", "user:42"));
    CHECK(!globMatch("user:*", "session:1"));
    CHECK(globMatch("*:name", "user:1:name"));
    CHECK(globMatch("a*b*c", "aXXbYYc"));
    CHECK(!globMatch("a*b*c", "aXXbYY"));
    CHECK(globMatch("**a**", "bab"));
}

TEST(glob_question_mark) {
    CHECK(globMatch("h?llo", "hello"));
    CHECK(globMatch("h?llo", "hallo"));
    CHECK(!globMatch("h?llo", "hllo"));
}

TEST(glob_character_classes) {
    CHECK(globMatch("h[ae]llo", "hello"));
    CHECK(globMatch("h[ae]llo", "hallo"));
    CHECK(!globMatch("h[ae]llo", "hillo"));
    CHECK(globMatch("h[^e]llo", "hallo"));
    CHECK(!globMatch("h[^e]llo", "hello"));
    CHECK(globMatch("key[0-9]", "key7"));
    CHECK(!globMatch("key[0-9]", "keyx"));
    CHECK(globMatch("key[9-0]", "key5"));  // reversed range is normalised
}

TEST(glob_escapes) {
    CHECK(globMatch("a\\*b", "a*b"));
    CHECK(!globMatch("a\\*b", "aXb"));
    CHECK(globMatch("what\\?", "what?"));
    CHECK(globMatch("[\\]]", "]"));
}

TEST(glob_pathological_pattern_is_fast) {
    // Exponential backtracking would make this take forever.
    const std::string text(5000, 'a');
    CHECK(!globMatch("*a*a*a*a*a*a*a*a*a*a*b", text));
}
