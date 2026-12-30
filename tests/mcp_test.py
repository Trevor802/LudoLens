"""Talks to ludolens-mcp.exe the way an AI program does. Usage: mcp_test.py <ludolens-mcp.exe> <script_test.exe>
script_test.exe plays the game; no other game may be connected."""
import base64, io, json, os, shutil, subprocess, sys, tempfile, threading, time

mcp, test = map(os.path.abspath, sys.argv[1:3])
failures = 0
def check(ok, what):
    global failures
    print("ok  " if ok else "FAIL", what)
    failures += not ok

class Client:
    def __init__(self, program=mcp):
        self.p = subprocess.Popen([program], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.n = 0
    def raw(self, line):
        self.p.stdin.write(line.encode() + b"\n"); self.p.stdin.flush()
    def read(self):
        return json.loads(self.p.stdout.readline())
    def ask(self, method, params=None, id=None):
        self.n += 1
        m = {"jsonrpc": "2.0", "id": id if id is not None else self.n, "method": method}
        if params is not None: m["params"] = params
        self.raw(json.dumps(m))
        r = self.read()
        assert r["id"] == m["id"], r
        return r
    def call(self, tool, meta=None, **arguments):
        return self.ask("tools/call", {"name": tool, "arguments": arguments, **({"_meta": meta} if meta else {})})["result"]

META = {"io.modelcontextprotocol/protocolVersion": "2026-07-28", "io.modelcontextprotocol/clientCapabilities": {}, "io.modelcontextprotocol/clientInfo": {"name": "test", "version": "1"}}
c = Client()
# the older way
r = c.ask("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}})["result"]
check(r["protocolVersion"] == "2025-06-18" and "tools" in r["capabilities"], "initialize")
told = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ai", "modding.md"), encoding="utf-8").read().strip()
check(r["instructions"] == told and "# How to make a mod" in told, "what the AI is told comes from ai/modding.md")
with tempfile.TemporaryDirectory() as folder:
    alone = Client(shutil.copy(mcp, folder))
    ask = lambda: alone.ask("initialize", {"protocolVersion": "2025-06-18"})["result"]["instructions"]
    check("ai/modding.md" in ask() and "missing" in ask(), "without that file it says so")
    os.mkdir(os.path.join(folder, "ai"))
    open(os.path.join(folder, "ai", "modding.md"), "w", encoding="utf-8").write("Changed \u6728\n")
    check(ask() == "Changed \u6728", "a change counts at once")
    alone.p.stdin.close(); alone.p.wait(10)
check(c.ask("initialize", {"protocolVersion": "1999-01-01"})["result"]["protocolVersion"] == "2025-11-25", "initialize with an unknown version")
c.raw('{"jsonrpc": "2.0", "method": "notifications/initialized"}')
check(c.ask("ping")["result"] == {}, "ping")
tools = c.ask("tools/list")["result"]["tools"]
check(len(tools) == 18 and all(t["inputSchema"]["type"] == "object" and "game" in t["inputSchema"]["properties"] and set(t["inputSchema"]["required"]) <= set(t["inputSchema"]["properties"]) for t in tools), "tools/list")
check(c.ask("no/such")["error"]["code"] == -32601 and c.ask("tools/call", {"name": "nope"})["error"]["code"] == -32602, "unknown methods and tools")
c.raw("not json"); check(c.read()["error"]["code"] == -32700, "no JSON")
# the way since 2026-07-28
r = c.ask("server/discover", {"_meta": META}, id="discover-1")["result"]
check(r["resultType"] == "complete" and "2026-07-28" in r["supportedVersions"] and r["ttlMs"] > 0 and r["cacheScope"] == "public" and r["instructions"] == told, "server/discover")
r = c.ask("tools/list", {"_meta": META})["result"]
check(r["resultType"] == "complete" and r["tools"] == tools, "tools/list of the new revision")
r = c.ask("tools/list", {"_meta": {**META, "io.modelcontextprotocol/protocolVersion": "2030-01-01"}})["error"]
check(r["code"] == -32022 and r["data"]["requested"] == "2030-01-01", "a version that is not known")
check(c.ask("tools/list", {"_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28"}})["error"]["code"] == -32602, "a request without capabilities")
r = c.call("status")
check(r["isError"] and "No game is connected" in r["content"][0]["text"], "no game yet")

game = subprocess.Popen([test, "ai"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env={**os.environ, "LUDOLENS_AI_WAIT": "1"})
while (line := game.stdout.readline()) and b"READY" not in line: pass
r = c.call("status")
check(not r["isError"] and "The game answers: yes" in r["content"][0]["text"] and "resultType" not in r, "the game is found without a restart")
r = c.call("run_lua", META, code="'屋 \t' .. 1.5", game="SCRIPT")
check(not r["isError"] and r["content"][0]["text"] == "屋 \t1.5\n" and r["resultType"] == "complete", "a call of the new revision, with the name of the game")
def only(process):
    p = subprocess.run([mcp, "--game", str(process)], input=b'{"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "status"}}\n', capture_output=True)
    return json.loads(p.stdout)["result"]["isError"]
check(not only(game.pid) and only(game.pid + 1), "bound to one game")
check(c.call("status", game="other")["isError"] and not c.call("status", game=game.pid)["isError"], "choosing a game")
def pictures(r):
    from PIL import Image
    return [Image.open(io.BytesIO(base64.b64decode(p["data"]))).convert("RGB") for p in r["content"] if p["type"] == "image"]
near = lambda a, b: all(abs(x - y) < 12 for x, y in zip(a, b))
r = c.call("screenshot"); p = pictures(r)
check(not r["isError"] and len(p) == 1 and near(p[0].getpixel((10, 10)), (200, 0, 0)) and near(p[0].getpixel((300, 200)), (0, 200, 0)) and 550 < p[0].width <= 600, "a picture, without the frame of the window")
r = c.call("screenshot", code="print('hello')", after=[300, 0], area=[0.5, 0.5, 0.5, 0.5]); p = pictures(r)
check(not r["isError"] and "hello" in r["content"][0]["text"] and len(p) == 2 and "After 0" in r["content"][1]["text"] and p[0].width < 310 and near(p[0].getpixel((5, 5)), (0, 200, 0)), "several pictures of a part, with code")
t = time.time(); r = c.call("screenshot", code="local t = createTimer() t.Interval = 700 t.OnTimer = function() t.destroy() print('fell down') end", when="fell down", after=[0, 100])
check(not r["isError"] and len(pictures(r)) == 2 and "No new line" not in r["content"][0]["text"] and 0.7 < time.time() - t < 3, "pictures that wait for the log")
r = c.call("screenshot", code="nothing.x = 1")
check(r["isError"] and "The code failed" in r["content"][0]["text"] and len(pictures(r)) == 1, "a picture with code that fails")
check(all(c.call("screenshot", **a)["isError"] for a in ({"after": [99999]}, {"after": 5}, {"after": [1] * 7}, {"area": [0, 0, 1]}, {"area": [0, 0, 0, 1]}, {"code": 5}, {"when": ""})), "screenshots that make no sense")
r = c.call("find_assets", text="atlas0"); number = r["content"][0]["text"].split("\n")[1].split()[0]
r = c.call("view_asset", asset=number); p = pictures(r)
check(not r["isError"] and "Width: 2" in r["content"][0]["text"] and len(p) == 1 and p[0].size == (256, 128) and near(p[0].getpixel((20, 20)), (200, 0, 0)) and near(p[0].getpixel((240, 100)), (128, 128, 128)), "the picture of an asset")
# two calls at the same time, and one that is taken back
for i, m in ((100, {"name": "read_log", "arguments": {"after": 10**6, "wait": 2}}), (101, {"name": "read_log", "arguments": {"after": 10**6, "wait": 1}}), (102, {"name": "status"})):
    c.raw(json.dumps({"jsonrpc": "2.0", "id": i, "method": "tools/call", "params": m}))
c.raw(json.dumps({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": 100}}))
check([c.read()["id"], c.read()["id"]] == [102, 101], "calls at the same time")
check(c.ask("ping")["result"] == {}, "no answer to a call that was taken back")
# the game ends during a call
c.raw(json.dumps({"jsonrpc": "2.0", "id": 200, "method": "tools/call", "params": {"name": "read_log", "arguments": {"after": 10**6, "wait": 20}}}))
threading.Timer(0.3, game.kill).start()
r = c.read()
check(r["id"] == 200 and r["result"]["isError"] and "ended" in r["result"]["content"][0]["text"], "the game ends during a call")
game.wait()
check("No game" in c.call("status")["content"][0]["text"], "and is gone")
c.p.stdin.close()
check(c.p.wait(5) == 0, "ends with its input")
print(f"{failures} FAILED" if failures else "ALL PASSED")
sys.exit(failures != 0)
