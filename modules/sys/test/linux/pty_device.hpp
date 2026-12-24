#ifndef __SIHD_SYS_TEST_PTY_DEVICE_HPP__
#define __SIHD_SYS_TEST_PTY_DEVICE_HPP__

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <string>
#include <utility>

#include <gtest/gtest.h>

namespace test
{

// a pseudo terminal: the port under test is its slave side, the test plays the device behind the master side
class PtyDevice
{
    public:
        PtyDevice() = default;
        ~PtyDevice() { this->unplug(); }

        PtyDevice(const PtyDevice &) = delete;
        PtyDevice & operator=(const PtyDevice &) = delete;

        void plug()
        {
            _fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
            ASSERT_NE(_fd, -1);
            ASSERT_EQ(grantpt(_fd), 0);
            ASSERT_EQ(unlockpt(_fd), 0);
            const char *path = ptsname(_fd);
            ASSERT_NE(path, nullptr);
            _path = path;
        }

        void unplug()
        {
            if (_fd != -1)
                ::close(std::exchange(_fd, -1));
        }

        const std::string & path() const { return _path; }

        // master side: its termios ioctls read those of the port
        int fd() const { return _fd; }

        void send(const std::string & bytes)
        {
            ASSERT_EQ(::write(_fd, bytes.data(), bytes.size()), static_cast<ssize_t>(bytes.size()));
        }

        std::string receive()
        {
            std::array<char, 64> buffer {};
            const ssize_t received = ::read(_fd, buffer.data(), buffer.size());
            return received > 0 ? std::string(buffer.data(), static_cast<size_t>(received)) : "";
        }

        // reads until size bytes arrived, gives up after 5 seconds of silence
        std::string receive_exactly(size_t size)
        {
            std::string bytes;
            pollfd readable {.fd = _fd, .events = POLLIN, .revents = 0};
            while (bytes.size() < size && ::poll(&readable, 1, 5000) == 1)
            {
                const std::string part = this->receive();
                if (part.empty())
                    break;
                bytes += part;
            }
            return bytes;
        }

    private:
        int _fd = -1;
        std::string _path;
};

} // namespace test

#endif
