#include <string>
#include <vector>

#include "protocol/resp_parser.hpp"
#include "protocol/resp_writer.hpp"
#include "test_framework.hpp"

using vaderis::protocol::encodeCommand;
using vaderis::protocol::ParserLimits;
using vaderis::protocol::ParseStatus;
using vaderis::protocol::RespParser;
using vaderis::protocol::RespWriter;
using Args = std::vector<std::string>;

namespace {

ParseStatus parseOne(RespParser& parser, const std::string& bytes, Args& args) {
    parser.feed(bytes.data(), bytes.size());
    return parser.next(args);
}

} // namespace

TEST(resp_parses_single_command) {
    RespParser parser;
    Args args;
    CHECK(parseOne(parser, "*2\r\n$3\r\nGET\r\n$3\r\nkey\r\n", args) == ParseStatus::Complete);
    CHECK_EQ(args.size(), std::size_t{2});
    CHECK_EQ(args[0], std::string("GET"));
    CHECK_EQ(args[1], std::string("key"));
    CHECK(parser.next(args) == ParseStatus::Incomplete);
    CHECK_EQ(parser.bufferedBytes(), std::size_t{0});
}

TEST(resp_parses_pipelined_commands_from_one_read) {
    RespParser parser;
    const std::string data = encodeCommand({"SET", "a", "1"}) + encodeCommand({"GET", "a"}) + encodeCommand({"PING"});
    parser.feed(data.data(), data.size());
    Args args;
    CHECK(parser.next(args) == ParseStatus::Complete);
    CHECK_EQ(args, (Args{"SET", "a", "1"}));
    CHECK(parser.next(args) == ParseStatus::Complete);
    CHECK_EQ(args, (Args{"GET", "a"}));
    CHECK(parser.next(args) == ParseStatus::Complete);
    CHECK_EQ(args, (Args{"PING"}));
    CHECK(parser.next(args) == ParseStatus::Incomplete);
}

TEST(resp_handles_command_split_at_every_byte) {
    const std::string data = encodeCommand({"SET", "key", "hello world"}) + encodeCommand({"GET", "key"});
    RespParser parser;
    std::vector<Args> commands;
    Args args;
    for (const char byte : data) {
        parser.feed(&byte, 1);
        ParseStatus status;
        while ((status = parser.next(args)) == ParseStatus::Complete) {
            commands.push_back(args);
        }
        CHECK(status == ParseStatus::Incomplete);
    }
    CHECK_EQ(commands.size(), std::size_t{2});
    CHECK_EQ(commands[0], (Args{"SET", "key", "hello world"}));
    CHECK_EQ(commands[1], (Args{"GET", "key"}));
}

TEST(resp_bulk_strings_are_binary_safe) {
    const std::string binary("a\r\nb\0c", 6);
    RespParser parser;
    Args args;
    CHECK(parseOne(parser, encodeCommand({"SET", "k", binary}), args) == ParseStatus::Complete);
    CHECK_EQ(args[2].size(), std::size_t{6});
    CHECK_EQ(args[2], binary);
}

TEST(resp_accepts_empty_bulk_string) {
    RespParser parser;
    Args args;
    CHECK(parseOne(parser, "*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$0\r\n\r\n", args) == ParseStatus::Complete);
    CHECK_EQ(args[2], std::string());
}

TEST(resp_utf8_length_is_counted_in_bytes) {
    const std::string text = "h\xC3\xA9llo";  // "héllo": 5 characters, 6 bytes
    RespParser parser;
    Args args;
    CHECK(parseOne(parser, encodeCommand({"SET", "k", text}), args) == ParseStatus::Complete);
    CHECK_EQ(args[2], text);
    // A length that counts characters instead of bytes must not parse.
    RespParser wrong;
    CHECK(parseOne(wrong, "*1\r\n$5\r\nh\xC3\xA9llo\r\n", args) == ParseStatus::Error);
}

TEST(resp_parses_inline_commands) {
    RespParser parser;
    Args args;
    CHECK(parseOne(parser, "SET  key   value\r\n", args) == ParseStatus::Complete);
    CHECK_EQ(args, (Args{"SET", "key", "value"}));
    CHECK(parseOne(parser, "\r\n\nPING\n", args) == ParseStatus::Complete);  // blank lines skipped
    CHECK_EQ(args, (Args{"PING"}));
}

TEST(resp_ignores_empty_multibulk) {
    RespParser parser;
    Args args;
    CHECK(parseOne(parser, "*0\r\n*-1\r\n*1\r\n$4\r\nPING\r\n", args) == ParseStatus::Complete);
    CHECK_EQ(args, (Args{"PING"}));
}

TEST(resp_rejects_malformed_input) {
    const std::vector<std::string> malformed = {
        "*1\r\n:5\r\n",                 // integer where a bulk string is required
        "*1\r\n$abc\r\nx\r\n",          // non-numeric length
        "*1\r\n$+3\r\nabc\r\n",         // sign not allowed
        "*1\r\n$-5\r\n",                // negative bulk length
        "*1\r\n$3\r\nabcXY",            // missing CRLF after data
        "*x\r\n",                       // bad count
        "*99999999999999999999999\r\n", // overflow
    };
    for (const auto& input : malformed) {
        RespParser parser;
        Args args;
        CHECK(parseOne(parser, input, args) == ParseStatus::Error);
        CHECK(!parser.errorMessage().empty());
        // The error is sticky: the stream cannot be resynchronised.
        CHECK(parser.next(args) == ParseStatus::Error);
    }
}

TEST(resp_rejects_header_without_line_end) {
    RespParser parser;
    Args args;
    const std::string garbage = "*" + std::string(100, '1');
    CHECK(parseOne(parser, garbage, args) == ParseStatus::Error);
}

TEST(resp_enforces_bulk_and_request_limits_before_buffering) {
    ParserLimits limits;
    limits.maxBulkBytes = 10;
    limits.maxRequestBytes = 200;
    {
        RespParser parser(limits);
        Args args;
        // The declared length alone is rejected: the 1 GB payload is never awaited.
        CHECK(parseOne(parser, "*2\r\n$3\r\nGET\r\n$1000000000\r\n", args) == ParseStatus::Error);
    }
    {
        RespParser parser(limits);
        Args args;
        std::string many = "*20\r\n";
        for (int i = 0; i < 20; ++i) many += "$10\r\n0123456789\r\n";
        CHECK(parseOne(parser, many, args) == ParseStatus::Error);
    }
    {
        limits.maxArguments = 3;
        RespParser parser(limits);
        Args args;
        CHECK(parseOne(parser, "*4\r\n", args) == ParseStatus::Error);
    }
}

TEST(resp_rejects_oversized_inline_request) {
    ParserLimits limits;
    limits.maxInlineBytes = 16;
    RespParser parser(limits);
    Args args;
    CHECK(parseOne(parser, std::string(40, 'A'), args) == ParseStatus::Error);
}

TEST(resp_large_value_split_across_reads) {
    const std::string big(1 << 20, 'v');
    const std::string data = encodeCommand({"SET", "big", big});
    RespParser parser;
    Args args;
    std::size_t offset = 0;
    ParseStatus status = ParseStatus::Incomplete;
    while (offset < data.size()) {
        const std::size_t chunk = std::min<std::size_t>(4096, data.size() - offset);
        parser.feed(data.data() + offset, chunk);
        offset += chunk;
        status = parser.next(args);
        if (offset < data.size()) CHECK(status == ParseStatus::Incomplete);
    }
    CHECK(status == ParseStatus::Complete);
    CHECK_EQ(args[2].size(), big.size());
    CHECK(args[2] == big);
}

TEST(resp_writer_encodes_all_types) {
    std::string out;
    RespWriter writer(out);
    writer.simple("OK");
    writer.error("ERR bad");
    writer.integer(-42);
    writer.bulk("hi");
    writer.bulk("");
    writer.nullBulk();
    writer.arrayHeader(2);
    writer.nullArray();
    CHECK_EQ(out, std::string("+OK\r\n-ERR bad\r\n:-42\r\n$2\r\nhi\r\n$0\r\n\r\n$-1\r\n*2\r\n*-1\r\n"));
}

TEST(resp_writer_sanitizes_line_breaks_in_simple_strings) {
    std::string out;
    RespWriter writer(out);
    writer.error("ERR unknown command 'a\r\nb'");
    CHECK_EQ(out, std::string("-ERR unknown command 'a  b'\r\n"));
}
