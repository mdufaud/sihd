import weakref

import sihd

# an owner that already keeps its child is not kept by it: both would live forever
parent = sihd.util.Node("parent")
child = sihd.util.Node("child")
parent.add_child(child)
assert(parent.get_child("child") is child)
parent_alive = weakref.ref(parent)
del parent
assert(parent_alive() is None)
