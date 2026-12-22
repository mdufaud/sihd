#include <windows.h>

#include <algorithm>
#include <string_view>

#include <sihd/sys/SerialPort.hpp>

#include "internal/wait.hpp"
#include "internal/win_error.hpp"

using namespace sihd::util;
using enum sihd::util::ErrorCode;
using sihd::sys::internal::Win32Error;

namespace sihd::sys
{

namespace
{

constexpr char xon = 0x11;
constexpr char xoff = 0x13;
// for bytes the driver already holds: some drivers hand them after ReadFile returned
constexpr DWORD received_wait_ms = 1000;

BYTE to_parity(SerialPort::Parity parity)
{
    switch (parity)
    {
        case SerialPort::Parity::odd:
            return ODDPARITY;
        case SerialPort::Parity::even:
            return EVENPARITY;
        default:
            return NOPARITY;
    }
}

void set_attributes(DCB & attributes, const SerialPort::Settings & settings)
{
    const bool hardware = settings.flow_control == SerialPort::FlowControl::hardware;
    const bool software = settings.flow_control == SerialPort::FlowControl::software;

    attributes.BaudRate = settings.baud_rate;
    attributes.ByteSize = settings.data_bits;
    attributes.Parity = to_parity(settings.parity);
    attributes.StopBits = settings.stop_bits == SerialPort::StopBits::two ? TWOSTOPBITS : ONESTOPBIT;

    attributes.fOutxCtsFlow = hardware;
    attributes.fRtsControl = hardware ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
    attributes.fOutX = software;
    attributes.fInX = software;
    attributes.XonChar = xon;
    attributes.XoffChar = xoff;

    // raw bytes, whatever the last program left: windows only knows binary mode
    attributes.fBinary = TRUE;
    attributes.fParity = settings.parity != SerialPort::Parity::none;
    attributes.fErrorChar = FALSE;
    attributes.fNull = FALSE;
    attributes.fAbortOnError = FALSE;
    attributes.fOutxDsrFlow = FALSE;
    attributes.fDsrSensitivity = FALSE;
    attributes.fDtrControl = DTR_CONTROL_ENABLE;
}

// the drivers of an unplugged adapter answer one of these, the access was granted when it opened
bool is_unplugged(Win32Error error)
{
    switch (error.value)
    {
        case ERROR_ACCESS_DENIED:
        case ERROR_BAD_COMMAND:
        case ERROR_GEN_FAILURE:
        case ERROR_DEVICE_NOT_CONNECTED:
        case ERROR_OPERATION_ABORTED:
            return true;
        default:
            return false;
    }
}

// closed is for a port that was open
ErrorCode open_error_code(Win32Error error)
{
    return is_unplugged(error) ? io_error : error_from(error);
}

} // namespace

struct SerialPort::Impl
{
        Impl(HANDLE handle, const std::string & path): handle(handle), path(path)
        {
            reading.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
            writing.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        }

        ~Impl()
        {
            CloseHandle(handle);
            CloseHandle(reading.hEvent);
            CloseHandle(writing.hEvent);
        }

        Impl(const Impl &) = delete;
        Impl & operator=(const Impl &) = delete;

        Error last_error(std::string_view operation) const
        {
            const Win32Error error = Win32Error::last();
            if (is_unplugged(error))
                return Error(closed, "could not {} serial port '{}': unplugged", operation, path);
            return Error(error, "could not {} serial port '{}': {}", operation, path, error);
        }

        Error configure_error() const
        {
            const Win32Error error = Win32Error::last();
            return Error(open_error_code(error), "could not configure serial port '{}': {}", path, error);
        }

        Result<void> apply(const Settings & settings)
        {
            DCB attributes = {};
            attributes.DCBlength = sizeof(attributes);
            if (!GetCommState(handle, &attributes))
            {
                if (is_unplugged(Win32Error::last()))
                    return std::unexpected(this->configure_error());
                return std::unexpected(Error(invalid_argument, "'{}' is not a serial port", path));
            }

            set_attributes(attributes, settings);
            // no driver timeout: a read waits for its bytes until it is cancelled
            COMMTIMEOUTS timeouts = {};
            if (!SetCommTimeouts(handle, &timeouts))
                return std::unexpected(this->configure_error());
            if (!SetCommState(handle, &attributes))
            {
                if (Win32Error::last().value == ERROR_INVALID_PARAMETER)
                    return std::unexpected(Error(not_supported, "serial port '{}' refused its settings", path));
                return std::unexpected(this->configure_error());
            }
            // the bytes received at the previous speed are garbage
            if (!PurgeComm(handle, PURGE_RXCLEAR))
                return std::unexpected(this->configure_error());
            return {};
        }

        Error timeout_error(std::string_view operation) const
        {
            return Error(ErrorCode::timeout, "{} of serial port '{}': timed out", operation, path);
        }

        // cancelled once the timeout elapsed: the bytes moved before still count
        Result<size_t> finish(BOOL done, OVERLAPPED & transfer, DWORD wait_ms, std::string_view operation)
        {
            if (!done && GetLastError() != ERROR_IO_PENDING)
                return std::unexpected(this->last_error(operation));

            const DWORD waited = WaitForSingleObject(transfer.hEvent, wait_ms);
            if (waited != WAIT_OBJECT_0)
                CancelIoEx(handle, &transfer);
            DWORD moved = 0;
            const BOOL completed = GetOverlappedResult(handle, &transfer, &moved, TRUE);
            if (waited == WAIT_OBJECT_0 && !completed)
                return std::unexpected(this->last_error(operation));
            if (moved == 0)
                return std::unexpected(this->timeout_error(operation));
            return moved;
        }

        // ends once the size is reached
        Result<size_t> read(void *data, DWORD size, DWORD wait_ms)
        {
            const BOOL done = ReadFile(handle, data, size, nullptr, &reading);
            return this->finish(done, reading, wait_ms, "read");
        }

        Result<size_t> read_received(void *data, size_t size)
        {
            COMSTAT status = {};
            if (!ClearCommError(handle, nullptr, &status))
                return std::unexpected(this->last_error("read"));
            if (status.cbInQue == 0)
                return std::unexpected(this->timeout_error("read"));
            return this->read(data, static_cast<DWORD>(std::min<size_t>(size, status.cbInQue)), received_wait_ms);
        }

        HANDLE handle;
        std::string path;
        // one per direction: a thread may read while another writes
        OVERLAPPED reading {};
        OVERLAPPED writing {};
};

SerialPort::SerialPort() = default;

SerialPort::~SerialPort() = default;

SerialPort::SerialPort(SerialPort && other) noexcept = default;

SerialPort & SerialPort::operator=(SerialPort && other) noexcept = default;

Result<void> SerialPort::_open(const std::string & path, const Settings & settings)
{
    // COM10 and above only open through the device namespace, which takes every port
    const std::string device = path.starts_with(R"(\\)") ? path : R"(\\.\)" + path;
    // 0: a serial port is never shared
    HANDLE handle = CreateFileA(device.c_str(),
                                GENERIC_READ | GENERIC_WRITE,
                                0,
                                nullptr,
                                OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        const Win32Error error = Win32Error::last();
        if (error.value == ERROR_ACCESS_DENIED)
            return std::unexpected(Error(would_block, "could not open serial port '{}': already in use", path));
        return std::unexpected(Error(open_error_code(error), "could not open serial port '{}': {}", path, error));
    }
    auto impl = std::make_unique<Impl>(handle, path);
    if (impl->reading.hEvent == nullptr || impl->writing.hEvent == nullptr)
    {
        return std::unexpected(
            Error(io_error, "could not create the events of serial port '{}': {}", path, Win32Error::last()));
    }

    auto applied = impl->apply(settings);
    SIHD_UNEXPECTED_RETURN(applied);

    _impl = std::move(impl);
    return {};
}

void SerialPort::close()
{
    _impl.reset();
}

Result<size_t> SerialPort::read(void *data, size_t size, Duration timeout)
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (size == 0)
        return 0;

    if (timeout.get() == 0)
        return _impl->read_received(data, size);

    // wait for one byte, then take what came with it
    auto first = _impl->read(data, 1, internal::deadline_ms(timeout));
    if (!first || size == 1)
        return first;
    auto rest = _impl->read_received(static_cast<char *>(data) + 1, size - 1);
    return *first + rest.value_or(0);
}

Result<size_t> SerialPort::write(ArrByteView data, Duration timeout)
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (data.size() == 0)
        return 0;

    const DWORD size = static_cast<DWORD>(std::min<size_t>(data.size(), MAXDWORD));
    const BOOL done = WriteFile(_impl->handle, data.data(), size, nullptr, &_impl->writing);
    return _impl->finish(done, _impl->writing, internal::deadline_ms(timeout), "write");
}

Result<void> SerialPort::drain()
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (!FlushFileBuffers(_impl->handle))
        return std::unexpected(_impl->last_error("drain"));
    return {};
}

Result<void> SerialPort::discard()
{
    auto checked = this->_check_open();
    SIHD_UNEXPECTED_RETURN(checked);
    if (!PurgeComm(_impl->handle, PURGE_RXCLEAR | PURGE_TXCLEAR))
        return std::unexpected(_impl->last_error("discard"));
    return {};
}

Result<int> SerialPort::pollable_fd() const
{
    return std::unexpected(Error(not_supported, "a serial port has no pollable fd on windows"));
}

} // namespace sihd::sys
