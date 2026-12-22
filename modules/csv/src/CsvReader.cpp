#include <fmt/format.h>

#include <sihd/csv/CsvReader.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Result.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/str.hpp>

using namespace sihd::util;
using enum ErrorCode;

namespace sihd::csv
{

SIHD_NEW_LOGGER("sihd::csv");

namespace
{

int count_unescaped_quotes(std::string_view view)
{
    int idx = 0;
    int count = 0;

    while (view.size() > 0)
    {
        idx = str::find_char_not_escaped(view, '"', '"');
        if (idx < 0)
            break;
        view = view.substr(idx + 1);
        ++count;
    }

    return count;
}

} // namespace

CsvReader::CsvReader()
{
    this->_reset_line();

    _splitter.set_delimiter(",");
    _splitter.set_empty_delimitations(true);
    _splitter.set_open_escape_sequences("\"");

    _line_reader.set_read_buffsize(4096);
    _line_reader.set_delimiter_in_line(true);
    _line_reader.set_max_line_buffsize(_max_record_size);
}

CsvReader::CsvReader(const std::string & path): CsvReader()
{
    SIHD_UNEXPECTED_LOG(this->open(path));
}

CsvReader::~CsvReader() = default;

Result<void> CsvReader::set_delimiter(int c)
{
    if (std::isprint(c) == 0)
        return std::unexpected(Error(invalid_argument, "delimiter {} is not a printable character", c));
    _delimiter = c;
    _splitter.set_delimiter_char(_delimiter);
    return {};
}

Result<void> CsvReader::set_commentary(int c)
{
    if (std::isprint(c))
    {
        _comment = c;
        return {};
    }
    return std::unexpected(Error(invalid_argument, "commentary {} is not a printable character", c));
}

void CsvReader::set_timestamp_col(int n)
{
    _timestamp_col = n;
}

void CsvReader::set_timestamp_format(std::string format)
{
    _timestamp_fmt = std::move(format);
}

void CsvReader::set_max_record_size(size_t size)
{
    _max_record_size = size;
    _line_reader.set_max_line_buffsize(size);
}

Result<void> CsvReader::open(const std::string & path)
{
    this->_reset_line();
    return _line_reader.open(path);
}

bool CsvReader::is_open() const
{
    return _line_reader.is_open();
}

bool CsvReader::close()
{
    this->_reset_line();
    return _line_reader.close();
}

void CsvReader::_reset_line()
{
    _has_data = false;
    _line.clear();
    _csv_cols.clear();
}

Result<bool> CsvReader::read_next()
{
    this->_reset_line();
    if (!this->is_open())
        return std::unexpected(Error(not_initialized, "not open"));
    while (true)
    {
        auto line = _line_reader.read_next();
        SIHD_UNEXPECTED_RETURN(line);
        if (!*line)
            break;

        ArrCharView view;
        _line_reader.get_read_data(view);

        if (view.empty())
            continue;

        const bool searching_for_end_quote = _line.empty() == false;
        const bool is_commentary = !searching_for_end_quote && view[0] == _comment;
        const bool is_unnecessary_spaces = !searching_for_end_quote && str::is_all_spaces(view);

        if (is_commentary || is_unnecessary_spaces)
            continue;

        if (_max_record_size > 0 && _line.size() + view.size() > _max_record_size)
        {
            this->_reset_line();
            return std::unexpected(Error(overflow, "record exceeds the limit of {} bytes", _max_record_size));
        }
        _line.append(view.data(), view.size());

        const bool odd_quotes = count_unescaped_quotes(view) % 2;
        const bool quotes_are_even = searching_for_end_quote ? odd_quotes : !odd_quotes;

        if (quotes_are_even)
        {
            // the last line of a file may end without its line feed
            if (_line.ends_with('\n'))
            {
                _line.pop_back();
                if (_line.ends_with('\r'))
                    _line.pop_back();
            }
            _has_data = true;
            return true;
        }
    }
    if (!_line.empty())
        return std::unexpected(Error(invalid_argument, "unterminated quoted field at the end of the file"));
    return false;
}

bool CsvReader::get_read_data(ArrCharView & view) const
{
    if (_has_data == false)
        return false;
    view = _line;
    return true;
}

Result<Timestamp> CsvReader::get_read_timestamp() const
{
    if (_has_data == false)
        return std::unexpected(Error(not_initialized, "no data read"));
    if (_timestamp_col < 0)
        return std::unexpected(Error(not_initialized, "no timestamp column set"));

    const auto & columns = this->columns();

    if ((int)columns.size() <= _timestamp_col)
        return std::unexpected(Error(not_found, "no column at index {}", _timestamp_col));

    const auto & time_str = columns.at(_timestamp_col);

    if (_timestamp_fmt.empty())
    {
        auto value = str::convert_from_string<int64_t>(time_str);
        SIHD_UNEXPECTED_RETURN(value);
        return Timestamp(*value);
    }
    Timestamp timestamp;
    if (!timestamp.from_str(time_str, _timestamp_fmt))
        return std::unexpected(
            Error(invalid_argument, "cannot process timestamp value '{}' with format '{}'", time_str, _timestamp_fmt));
    return timestamp;
}

const std::vector<std::string> & CsvReader::columns() const
{
    if (_has_data && _csv_cols.empty())
    {
        _csv_cols = _splitter.split(_line);
        for (auto & col : _csv_cols)
        {
            col = str::remove_escape_char(col, '"');
        }
    }
    return _csv_cols;
}

} // namespace sihd::csv
