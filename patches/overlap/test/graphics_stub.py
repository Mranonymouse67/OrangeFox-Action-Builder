# Builds the two pieces of graphics.cpp that the patch edits.
import re, sys
s = open(sys.argv[1]).read()
block = re.search(r'    if \(gr_gpu\) \{\n        if \(ofgpu_present\(.*?\n        return;\n    \}\n', s, re.S).group(0)
open(sys.argv[2], "w").write("void gr_flip() {\n" + block + "}\nvoid gr_fb_blank(bool blank)\n{\n}\n")
