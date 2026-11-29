#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

class LineCollector
{
public:
    static constexpr auto kDefaultMaxLineLength = 4096uz;

    /**
     * @brief Collect data into lines
     *
     * @param max_line_length buffered data without a newline is discarded beyond this, to
     * bound the memory use (e.g., for a peer which never sends a newline)
     */
    explicit LineCollector(size_t max_line_length = kDefaultMaxLineLength)
        : m_max_line_length(max_line_length)
    {
    }

    void Push(std::string_view data)
    {
        m_buffer += data;

        if (m_buffer.size() > m_max_line_length && m_buffer.find('\n') == std::string::npos)
        {
            m_buffer.clear();
        }
    }

    // Return the next complete line (without the newline), if any
    std::optional<std::string> Poll()
    {
        auto newline = m_buffer.find('\n');
        if (newline == std::string::npos)
        {
            return std::nullopt;
        }

        auto line = m_buffer.substr(0, newline);
        m_buffer.erase(0, newline + 1);

        return line;
    }

private:
    const size_t m_max_line_length;
    std::string m_buffer;
};
