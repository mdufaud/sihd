#include <unistd.h>

#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// sihd headers first: Xlib poisons common identifiers (None, Status, True, False) with its macros
#include <sihd/sys/Bitmap.hpp>
#include <sihd/sys/Poll.hpp>
#include <sihd/util/Defer.hpp>
#include <sihd/util/Logger.hpp>

#include "../internal/deadline.hpp"
#include "../internal/mime_fetch.hpp"
#include "clipboard.hpp"
#include "x11_display.hpp"
#include <X11/Xatom.h>
#include <X11/Xlib.h>

// INCR transfers are unsupported: selections are limited to ~16 MB

namespace sihd::sys::clipboard::x11
{

using namespace sihd::util;

SIHD_NEW_LOGGER("sihd::sys::clipboard::x11");

namespace
{

struct TargetData
{
        Atom target;
        const unsigned char *data = nullptr;
        unsigned long size = 0;
};

struct ClipboardSession;

// The server's current time: selection requests want a real timestamp, not CurrentTime (ICCCM);
// changing a property on our own window hands it back through PropertyNotify
Time server_timestamp(ClipboardSession & session);

struct ClipboardSession
{
        sihd::sys::x11::DisplayConnection conn;
        Window window = 0;
        Atom property = 0;
        Atom selection = 0;
        Time timestamp = CurrentTime;
        Poll poll {1};

        bool open()
        {
            if (conn.display == nullptr)
            {
                SIHD_LOG(error, "x11: could not open the display");
                return false;
            }

            window = XCreateSimpleWindow(conn.display,
                                         DefaultRootWindow(conn.display),
                                         -10,
                                         -10,
                                         1,
                                         1,
                                         0,
                                         BlackPixel(conn.display, DefaultScreen(conn.display)),
                                         WhitePixel(conn.display, DefaultScreen(conn.display)));
            property = XInternAtom(conn.display, "SIHD_CLIPBOARD", False);
            selection = XInternAtom(conn.display, "CLIPBOARD", False);
            poll.set_read_fd(ConnectionNumber(conn.display));
            timestamp = server_timestamp(*this);
            return true;
        }

        void close_window()
        {
            if (window == 0)
                return;
            if (conn.display != nullptr)
                XDestroyWindow(conn.display, window);
            window = 0;
        }
};

bool wait_for_x_event(ClipboardSession & session, Timestamp deadline)
{
    while (XPending(session.conn.display) == 0)
    {
        session.poll.poll(internal::poll_timeout_ms(deadline));
        if (session.poll.polling_error() || internal::steady_now() >= deadline)
            return false;
    }
    return true;
}

Time server_timestamp(ClipboardSession & session)
{
    Display *display = session.conn.display;
    const Atom atom = XInternAtom(display, "SIHD_TIMESTAMP", False);
    XSelectInput(display, session.window, PropertyChangeMask);
    unsigned char dummy = 0;
    XChangeProperty(display, session.window, atom, XA_INTEGER, 8, PropModeAppend, &dummy, 1);
    XFlush(display);

    const Timestamp deadline = internal::deadline_from_now(get_timeout);
    for (;;)
    {
        if (!wait_for_x_event(session, deadline))
            return CurrentTime;
        XEvent event;
        XNextEvent(display, &event);
        if (event.type == PropertyNotify && event.xproperty.atom == atom)
            return event.xproperty.time;
    }
}

bool read_selection_property(ClipboardSession & session, ArrByte & out)
{
    Display *display = session.conn.display;

    Atom type = None;
    int format = 0;
    unsigned long nitems = 0;
    unsigned long bytes_after = 0;
    unsigned char *data = nullptr;

    const long chunk_units = 0xFFFFFF;

    // XGetWindowProperty offsets and lengths are 4-byte units, not elements.
    for (long offset = 0;; offset += chunk_units)
    {
        if (XGetWindowProperty(display,
                               session.window,
                               session.property,
                               offset,
                               0xFFFFFF,
                               False,
                               AnyPropertyType,
                               &type,
                               &format,
                               &nitems,
                               &bytes_after,
                               &data)
            != Success)
        {
            return false;
        }

        if (data != nullptr)
        {
            // First round only: an INCR type means the owner chunks, unsupported.
            if (offset == 0 && type == XInternAtom(display, "INCR", False))
            {
                SIHD_LOG(error, "x11: clipboard data too large, INCR transfers are not supported");
                XFree(data);
                return false;
            }
            // Xlib hands format-32 properties back as long arrays.
            const size_t item_size = format == 32 ? sizeof(long) : static_cast<size_t>(format) / 8;
            if (static_cast<size_t>(nitems) * item_size > internal::max_clipboard_bytes - out.size())
            {
                SIHD_LOG(error, "x11: clipboard data over {} bytes", internal::max_clipboard_bytes);
                XFree(data);
                return false;
            }
            out.push_back(reinterpret_cast<const int8_t *>(data), static_cast<size_t>(nitems) * item_size);
            XFree(data);
        }

        if (bytes_after == 0)
            return true;
    }
}

bool convert_selection(ClipboardSession & session, Atom target, ArrByte & out, Timestamp deadline)
{
    Display *display = session.conn.display;

    out.clear();
    XConvertSelection(display, session.selection, target, session.property, session.window, session.timestamp);
    XFlush(display);

    for (;;)
    {
        if (!wait_for_x_event(session, deadline))
            return false;

        XEvent event;
        XNextEvent(display, &event);
        if (event.type != SelectionNotify)
            continue;

        if (event.xselection.property == None)
            return false;

        return read_selection_property(session, out);
    }
}

Atom target_atom(Display *display, ZStringView mime_str)
{
    if (mime_str == mime::utf8_text)
        return XInternAtom(display, "UTF8_STRING", False);
    if (mime_str == mime::plain_text)
        return XA_STRING;
    return XInternAtom(display, mime_str.c_str(), False);
}

std::optional<std::string> target_mime(Display *display, Atom target)
{
    if (target == XA_STRING)
        return std::string(mime::plain_text);

    char *name = XGetAtomName(display, target);
    if (name == nullptr)
        return std::nullopt;
    std::string owned(name);
    XFree(name);

    // TEXT is latin-1 per the ICCCM: under text/plain, not utf-8.
    if (owned == "UTF8_STRING")
        return std::string(mime::utf8_text);
    if (owned == "TEXT")
        return std::string(mime::plain_text);
    return owned;
}

bool is_protocol_target(std::string_view target)
{
    for (std::string_view protocol_target : {"TARGETS", "MULTIPLE", "TIMESTAMP", "SAVE_TARGETS"})
    {
        if (target == protocol_target)
            return true;
    }
    return false;
}

std::optional<std::vector<std::string>> read_targets(ClipboardSession & session, Timestamp deadline)
{
    Display *display = session.conn.display;

    ArrByte data;
    if (!convert_selection(session, XInternAtom(display, "TARGETS", False), data, deadline) || data.empty())
        return std::nullopt;

    // TARGETS is a format-32 property: Xlib hands it back as a long array.
    std::vector<std::string> targets;
    const unsigned long *atoms = reinterpret_cast<const unsigned long *>(data.data());
    for (size_t i = 0; i < data.size() / sizeof(unsigned long); ++i)
    {
        auto mime_str = target_mime(display, static_cast<Atom>(atoms[i]));
        // Several targets (TEXT, UTF8_STRING) canonicalize to the same mime.
        if (mime_str.has_value() && !is_protocol_target(*mime_str)
            && std::ranges::contains(targets, *mime_str) == false)
            targets.push_back(std::move(*mime_str));
    }
    return targets;
}

bool serve_selection_once(ClipboardSession & session,
                          const std::vector<Atom> & offered_targets,
                          const std::vector<TargetData> & data_targets,
                          Timestamp deadline)
{
    Display *display = session.conn.display;

    XSetSelectionOwner(display, session.selection, session.window, session.timestamp);
    if (XGetSelectionOwner(display, session.selection) != session.window)
    {
        SIHD_LOG(error, "x11: failed to become clipboard owner");
        return false;
    }
    XFlush(display);

    const Atom targets_atom = XInternAtom(display, "TARGETS", False);

    for (;;)
    {
        if (!wait_for_x_event(session, deadline))
        {
            SIHD_LOG(warning, "x11: no application requested the clipboard content in time, it will be lost");
            return false;
        }

        XEvent event;
        XNextEvent(display, &event);
        switch (event.type)
        {
            case SelectionRequest:
            {
                const XSelectionRequestEvent & request = event.xselectionrequest;
                if (request.selection != session.selection)
                    break;

                XSelectionEvent notify = {};
                notify.type = SelectionNotify;
                notify.display = request.display;
                notify.requestor = request.requestor;
                notify.selection = request.selection;
                notify.time = request.time;
                notify.target = request.target;
                notify.property = request.property;

                bool served = false;
                if (request.target == targets_atom)
                {
                    // XChangeProperty's count is an int.
                    if (offered_targets.size() <= static_cast<size_t>(std::numeric_limits<int>::max()))
                    {
                        XChangeProperty(display,
                                        request.requestor,
                                        request.property,
                                        XA_ATOM,
                                        32,
                                        PropModeReplace,
                                        reinterpret_cast<const unsigned char *>(offered_targets.data()),
                                        static_cast<int>(offered_targets.size()));
                    }
                    else
                    {
                        notify.property = None;
                    }
                }
                else
                {
                    const TargetData *data = nullptr;
                    for (const TargetData & target_data : data_targets)
                    {
                        if (target_data.target == request.target)
                        {
                            data = &target_data;
                            break;
                        }
                    }

                    if (data == nullptr || data->size > static_cast<unsigned long>(std::numeric_limits<int>::max()))
                    {
                        notify.property = None;
                    }
                    else
                    {
                        XChangeProperty(display,
                                        request.requestor,
                                        request.property,
                                        request.target,
                                        8,
                                        PropModeReplace,
                                        data->data,
                                        static_cast<int>(data->size));
                        served = true;
                    }
                }

                XSendEvent(display, request.requestor, False, 0, reinterpret_cast<XEvent *>(&notify));
                XFlush(display);

                if (served)
                    return true;
                break;
            }
            case SelectionClear:
                return false;
            default:
                break;
        }
    }
}

} // namespace

bool set_raw(const std::vector<RawContentView> & contents, Timestamp deadline)
{
    if (contents.empty())
        return false;

    ClipboardSession session;
    if (!session.open())
        return false;
    Defer defer_close([&] { session.close_window(); });

    Display *display = session.conn.display;

    const Atom targets_atom = XInternAtom(display, "TARGETS", False);

    std::vector<Atom> offered_targets = {targets_atom};
    std::vector<TargetData> data_targets;
    for (const RawContentView & content : contents)
    {
        const Atom target = target_atom(display, content.mime);
        offered_targets.push_back(target);
        data_targets.push_back(
            {target, reinterpret_cast<const unsigned char *>(content.data.data()), content.data.size()});
    }

    return serve_selection_once(session, offered_targets, data_targets, deadline);
}

std::vector<RawContent> get_wanted(const std::vector<std::string_view> & wanted_mimes)
{
    ClipboardSession session;
    if (!session.open())
        return {};
    Defer defer_close([&] { session.close_window(); });

    Display *display = session.conn.display;

    if (XGetSelectionOwner(display, session.selection) == None)
    {
        SIHD_LOG(debug, "x11: clipboard has no owner");
        return {};
    }

    const Timestamp deadline = internal::deadline_from_now(get_timeout);

    auto targets = read_targets(session, deadline);
    if (!targets.has_value())
        return {};

    const auto fetch_list = internal::mimes_to_fetch(*targets, wanted_mimes);

    std::vector<RawContent> contents;
    size_t total = 0;
    for (const auto & [offered_mime, label] : fetch_list)
    {
        ArrByte out;
        if (!convert_selection(session, target_atom(display, offered_mime), out, deadline) || out.empty()
            || out.size() > internal::max_clipboard_bytes - total)
            continue;
        total += out.size();
        contents.push_back(RawContent {label, std::move(out)});
    }
    return contents;
}

std::vector<RawContent> get_raw()
{
    return get_wanted({});
}

std::vector<RawContent> get_raw(const std::vector<std::string_view> & wanted_mimes)
{
    return get_wanted(wanted_mimes);
}

} // namespace sihd::sys::clipboard::x11
