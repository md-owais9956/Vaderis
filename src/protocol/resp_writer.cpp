#include "protocol/resp_writer.hpp"

namespace vaderis::protocol {

void RespWriter::appendLine(char prefix, std::string_view text) {
    out_.push_back(prefix);
    const std::size_t start = out_.size();
    out_.append(text.data(), text.size());
    for (std::size_t i = start; i < out_.size(); ++i) {
        if (out_[i] == '\r' || out_[i] == '\n') {
            out_[i] = ' ';
        }
    }
    out_.append("\r\n");
}

void RespWriter::simple(std::string_view text) { appendLine('+', text); }

void RespWriter::error(std::string_view message) { appendLine('-', message); }

void RespWriter::integer(long long value) {
    out_.push_back(':');
    out_.append(std::to_string(value));
    out_.append("\r\n");
}

void RespWriter::bulk(std::string_view data) {
    out_.push_back('$');
    out_.append(std::to_string(data.size()));
    out_.append("\r\n");
    out_.append(data.data(), data.size());
    out_.append("\r\n");
}

void RespWriter::nullBulk() { out_.append("$-1\r\n"); }

void RespWriter::arrayHeader(std::size_t count) {
    out_.push_back('*');
    out_.append(std::to_string(count));
    out_.append("\r\n");
}

void RespWriter::nullArray() { out_.append("*-1\r\n"); }

std::string encodeCommand(const std::vector<std::string>& args) {
    std::string out;
    RespWriter writer(out);
    writer.arrayHeader(args.size());
    for (const auto& arg : args) {
        writer.bulk(arg);
    }
    return out;
}

} // namespace vaderis::protocol
