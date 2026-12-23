import sys
import weakref

import sihd

# a reset frees the channels of a device, their python objects stay: the next channels take their addresses
for _ in range(20):
    freed_core = sihd.core.Core("freed")
    freed_device = sihd.core.DevPulsation("device", freed_core)
    assert(freed_device.set_conf(frequency=[500.0]))
    assert(freed_core.init())
    freed_channels = [freed_device.get_channel(name) for name in ("heartbeat", "activate")]
    assert(freed_core.start())
    assert(freed_core.stop())
    assert(freed_core.reset())

    core = sihd.core.Core("core")
    device = sihd.core.DevPulsation("device", core)
    assert(core.init())
    for name in ("heartbeat", "activate"):
        references = sys.getrefcount(device)
        channel = device.get_channel(name)
        assert(sys.getrefcount(device) == references + 1)
        # once only, a loop on get_channel must not pile references up
        assert(device.get_channel(name) is channel)
        assert(sys.getrefcount(device) == references + 1)

# an owner that already keeps its child is not kept by it: both would live forever
parent = sihd.util.Node("parent")
child = sihd.util.Node("child")
parent.add_child(child)
assert(parent.get_child("child") is child)
parent_alive = weakref.ref(parent)
del parent
assert(parent_alive() is None)
