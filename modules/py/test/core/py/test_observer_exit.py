import sihd

channel = sihd.core.Channel("channel", "int", 1)
channel.set_observer(lambda notified: None)
assert channel.write(0, 1)
