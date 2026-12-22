import sihd

channel = sihd.core.Channel("channel", "int", 1)
calls = []

channel.set_observer(lambda notified: calls.append("first"))
channel.set_observer(lambda notified: calls.append("second"))
assert channel.write(0, 1)

assert calls == ["second"], calls
