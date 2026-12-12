#include "protocol/resp_parser.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <utility>

namespace vaderis::protocol {
namespace {

// "*<n>\r\n" / "$<n>\r\n" headers never need more than this many characters.
constexpr std::size_t kMaxHeaderLine = 32;
// Accounting overhead per argument so that a flood of empty arguments still
// counts against maxRequestBytes (each one costs a std::string object).
constexpr std::size_t kPerArgumentOverhead = 32;
constexpr std::size_t kCompactThreshold = 64 * 1024;

std::string describeByte(char c) {
    const auto byte = static_cast<unsigned char>(c);
    if (std::isprint(byte)) {
        return std::string("'") + c + "'";
    }
    return "byte " + std::to_string(byte);
}

} // namespace

RespParser::RespParser(ParserLimits limits) : limits_(limits) {}

void RespParser::feed(const char* data, std::size_t size) {
    compact();
    buffer_.append(data, size);
}

void RespParser::compact() {
    if (pos_ == 0) {
        return;
    }
    if (pos_ == buffer_.size()) {
        buffer_.clear();
        pos_ = 0;
    } else if (pos_ >= kCompactThreshold && pos_ * 2 >= buffer_.size()) {
        // Amortised O(1): only shift when the consumed prefix dominates.
        buffer_.erase(0, pos_);
        pos_ = 0;
    }
}

ParseStatus RespParser::fail(std::string message) {
    error_ = std::move(message);
    return ParseStatus::Error;
}

ParseStatus RespParser::readHeaderNumber(long long& value) {
    // buffer_[pos_] is the type prefix ('*' or '$'); digits follow.
    const std::size_t start = pos_ + 1;
    const std::size_t limit = std::min(buffer_.size(), start + kMaxHeaderLine + 2);
    std::size_t lineEnd = std::string::npos;
    for (std::size_t i = start; i + 1 < limit; ++i) {
        if (buffer_[i] == '\r' && buffer_[i + 1] == '\n') {
            lineEnd = i;
            break;
        }
    }

    if (lineEnd == std::string::npos) {
        if (buffer_.size() - start >= kMaxHeaderLine + 2) {
            return fail("Protocol error: invalid length header");
        }
        return ParseStatus::Incomplete;
    }

    // Strict integer: optional '-', at least one digit, nothing else.
    std::size_t i = start;
    bool negative = false;
    if (i < lineEnd && buffer_[i] == '-') {
        negative = true;
        ++i;
    }
    if (i == lineEnd) {
        return fail("Protocol error: invalid length header");
    }
    long long result = 0;
    for (; i < lineEnd; ++i) {
        const char c = buffer_[i];
        if (c < '0' || c > '9') {
            return fail("Protocol error: invalid length header");
        }
        const int digit = c - '0';
        if (result > (std::numeric_limits<long long>::max() - digit) / 10) {
            return fail("Protocol error: length header out of range");
        }
        result = result * 10 + digit;
    }

    value = negative ? -result : result;
    pos_ = lineEnd + 2;
    return ParseStatus::Complete;
}

ParseStatus RespParser::parseInline(std::vector<std::string>& args) {
    const std::size_t newline = buffer_.find('\n', pos_);
    if (newline == std::string::npos) {
        if (buffer_.size() - pos_ > limits_.maxInlineBytes) {
            return fail("Protocol error: too big inline request");
        }
        return ParseStatus::Incomplete;
    }
    if (newline - pos_ > limits_.maxInlineBytes) {
        return fail("Protocol error: too big inline request");
    }

    std::size_t end = newline;
    if (end > pos_ && buffer_[end - 1] == '\r') {
        --end;
    }

    args.clear();
    std::size_t i = pos_;
    while (i < end) {
        while (i < end && (buffer_[i] == ' ' || buffer_[i] == '\t')) ++i;
        const std::size_t tokenStart = i;
        while (i < end && buffer_[i] != ' ' && buffer_[i] != '\t') ++i;
        if (i > tokenStart) {
            args.emplace_back(buffer_, tokenStart, i - tokenStart);
        }
    }

    pos_ = newline + 1;
    return args.empty() ? ParseStatus::Incomplete : ParseStatus::Complete;
}

ParseStatus RespParser::next(std::vector<std::string>& args) {
    if (!error_.empty()) {
        return ParseStatus::Error;
    }

    for (;;) {
        if (remainingArgs_ < 0) {
            // Between commands.
            if (pos_ >= buffer_.size()) {
                return ParseStatus::Incomplete;
            }

            if (buffer_[pos_] != '*') {
                const std::size_t before = pos_;
                const ParseStatus status = parseInline(args);
                // Blank inline lines are skipped; keep looking for a command.
                if (status == ParseStatus::Incomplete && pos_ != before) {
                    continue;
                }
                return status;
            }

            long long count = 0;
            const ParseStatus status = readHeaderNumber(count);
            if (status != ParseStatus::Complete) {
                return status;
            }
            if (count <= 0) {
                continue;  // "*0" and "*-1" are empty commands: ignore them.
            }
            if (static_cast<unsigned long long>(count) > limits_.maxArguments) {
                return fail("Protocol error: invalid multibulk length");
            }

            remainingArgs_ = count;
            bulkLength_ = -1;
            requestBytes_ = 0;
            args_.clear();
            // Never trust the declared count for allocation.
            args_.reserve(static_cast<std::size_t>(std::min<long long>(count, 16)));
        }

        while (remainingArgs_ > 0) {
            if (bulkLength_ < 0) {
                if (pos_ >= buffer_.size()) {
                    return ParseStatus::Incomplete;
                }
                if (buffer_[pos_] != '$') {
                    return fail("Protocol error: expected '$', got " + describeByte(buffer_[pos_]));
                }
                long long length = 0;
                const ParseStatus status = readHeaderNumber(length);
                if (status != ParseStatus::Complete) {
                    return status;
                }
                if (length < 0 || static_cast<unsigned long long>(length) > limits_.maxBulkBytes) {
                    return fail("Protocol error: invalid bulk length");
                }
                requestBytes_ += static_cast<std::size_t>(length) + kPerArgumentOverhead;
                if (requestBytes_ > limits_.maxRequestBytes) {
                    return fail("Protocol error: request exceeds max-request-bytes");
                }
                bulkLength_ = length;
            }

            const auto length = static_cast<std::size_t>(bulkLength_);
            if (buffer_.size() - pos_ < length + 2) {
                return ParseStatus::Incomplete;
            }
            if (buffer_[pos_ + length] != '\r' || buffer_[pos_ + length + 1] != '\n') {
                return fail("Protocol error: bulk string not terminated by CRLF");
            }

            args_.emplace_back(buffer_, pos_, length);
            pos_ += length + 2;
            bulkLength_ = -1;
            --remainingArgs_;
        }

        args.swap(args_);
        args_.clear();
        remainingArgs_ = -1;
        return ParseStatus::Complete;
    }
}

} // namespace vaderis::protocol
