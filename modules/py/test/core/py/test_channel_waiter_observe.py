import sihd

first = sihd.core.Channel("first", "int", 1)
second = sihd.core.Channel("second", "int", 1)
waiter = sihd.core.ChannelWaiter(first)

assert waiter.observe(second)
assert waiter.observing().name() == "second"

assert second.write(0, 1)
assert waiter.notifications() == 1
