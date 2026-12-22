import gc
import weakref

import sihd

root = sihd.util.Node("root")
child = sihd.util.Named("child")
root.add_child(child)

alive = weakref.ref(child)
del child
gc.collect()

assert alive() is not None, "child collected while its parent still holds it"
