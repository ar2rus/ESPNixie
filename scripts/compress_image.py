"""Generate ordinary gzip streams with a tighter DEFLATE search for 1 MiB OTA."""
import gzip
import zopfli.gzip

def compress(data):
    packed = zopfli.gzip.compress(data, numiterations=15)
    assert gzip.decompress(packed) == data
    return packed
