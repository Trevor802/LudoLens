import re,base64,os,glob,sys
d=os.path.expanduser("~/AppData/LocalLow/Oskar Stalberg/Townscaper/Saves/")
for f in sorted(glob.glob(d+'*.scape'),key=os.path.getmtime): print(os.path.basename(f),os.path.getsize(f),open(f,encoding='utf8').read().count('<V>'))
t=open(f,encoding='utf8').read()
open(sys.argv[1],'wb').write(base64.b64decode(re.search(r'<bigJpg>(.*?)</bigJpg>',t,re.S).group(1)))
