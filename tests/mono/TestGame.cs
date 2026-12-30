// A stand-in for a game, for mono_test.cpp: the few parts of UnityEngine that the runtime looks for, and code with known results.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using UnityEngine;

namespace UnityEngine {
    public struct Vector2 {
        public float x, y;
        public Vector2(float x, float y) { this.x = x; this.y = y; }
    }
    public struct Vector3 {
        public float x, y, z;
        public Vector3(float x, float y, float z) { this.x = x; this.y = y; this.z = z; }
    }
    public class Object {
        IntPtr m_CachedPtr = new IntPtr(1);
        static readonly List<Object> all = new List<Object>();
        string title = "";
        public Object() { all.Add(this); }
        public string name { get { if (m_CachedPtr == IntPtr.Zero) throw new NullReferenceException("destroyed"); return title; } set { title = value; } }
        public static Object[] FindObjectsOfType(Type type) { return all.Where(type.IsInstanceOfType).ToArray(); }
        public static void Destroy(Object o) { o.m_CachedPtr = IntPtr.Zero; all.Remove(o); }
    }
    public class MonoBehaviour : Object { }
    public enum LogType { Error, Assert, Warning, Log, Exception }
    public interface ILogHandler {
        void LogFormat(LogType type, Object context, string format, params object[] args);
        void LogException(Exception exception, Object context);
    }
    public class DebugLogHandler : ILogHandler {
        public int count;
        public void LogFormat(LogType type, Object context, string format, params object[] args) { ++count; }
        public void LogException(Exception exception, Object context) { ++count; }
    }
    public static class Debug {
        static readonly ILogHandler handler = new DebugLogHandler();
        public static void Log(object message) { handler.LogFormat(LogType.Log, null, "{0}", new object[] { message }); }
        public static void LogWarningFormat(string format, params object[] args) { handler.LogFormat(LogType.Warning, null, format, args); }
        public static void LogException(Exception e) { handler.LogException(e, null); }
    }
}

public struct One { public float a; }
public struct OneDouble { public double a; }
public struct Three { public byte a, b, c; }
public struct Pair { public int a; public string b; }
public struct Big { public long a, b, c; public float d; }

[StructLayout(LayoutKind.Explicit, Size = 24)]
public struct Union {
    [FieldOffset(0)] public int whole;
    [FieldOffset(0)] public float real;
    [FieldOffset(12)] public short late;
}
[StructLayout(LayoutKind.Sequential, Pack = 1)]
public struct Tight { public byte a; public double b; public short c; }
[StructLayout(LayoutKind.Sequential, Size = 20)]
public struct Padded { public int a; }
public struct Outer {
    struct Hidden { public byte x; public string s; }
    Hidden hidden;
    public KeyValuePair<int, string> pair;
    public Mood mood;
    public static Outer Of(byte x, string s) { return new Outer { hidden = new Hidden { x = x, s = s }, pair = new KeyValuePair<int, string>(x + 1, s + "!"), mood = Mood.Angry }; }
    public string Show() { return hidden.x + hidden.s + pair.Key + pair.Value + mood; }
}
public enum Mood : byte { Calm, Angry = 7 }

public struct Counter {
    public int value;
    public float scale;
    [MethodImpl(MethodImplOptions.NoInlining)] public int Add(int n) { value += n; return value; }
    [MethodImpl(MethodImplOptions.NoInlining)] public Vector3 Spread(float by) { return new Vector3(value, value * by, scale); }
}

public class Box<T> {
    public static T shared;
    public T content;
    [MethodImpl(MethodImplOptions.NoInlining)] public T Swap(T next) { T old = content; content = next; return old; }
    [MethodImpl(MethodImplOptions.NoInlining)] public static string Name(T of) { return typeof(T).Name + ":" + of; }
}

public static class Broken {
    public static int value = Fail();
    static int Fail() { throw new InvalidOperationException("broken on purpose"); }
}

public abstract class Shape {
    public abstract float Area();
    [MethodImpl(MethodImplOptions.NoInlining)] public virtual string Describe() { return "shape " + Area(); }
}
public class Square : Shape {
    public float side = 3;
    public override float Area() { return side * side; }
}

// Every way a value can be passed. All of them give a result that shows whether the arguments arrived.
public static class Abi {
    [MethodImpl(MethodImplOptions.NoInlining)] public static Union Overlap(Union u, int n) { u.whole += n; u.late += 1; return u; }
    [MethodImpl(MethodImplOptions.NoInlining)] public static Tight Packed(int n, Tight t) { t.b += n; ++t.c; return t; }
    [MethodImpl(MethodImplOptions.NoInlining)] public static Padded Wide(Padded p, string s) { p.a += s.Length; return p; }
    [MethodImpl(MethodImplOptions.NoInlining)] public static Outer Nested(string s, Outer o, long n) { return Outer.Of((byte)n, s + o.Show()); }
    [MethodImpl(MethodImplOptions.NoInlining)] public static DateTime Later(DateTime d, TimeSpan t) { return d + t; }
    [MethodImpl(MethodImplOptions.NoInlining)] public static KeyValuePair<string, double>? Generic(KeyValuePair<string, double>? p, double d) { return new KeyValuePair<string, double>(p.Value.Key, p.Value.Value + d); }
    const MethodImplOptions Keep = MethodImplOptions.NoInlining;
    [MethodImpl(Keep)] public static float Floats(float a, double b, float c, double d, float e, double f) { return (float)(a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f); }
    [MethodImpl(Keep)] public static double Mixed(int a, float b, long c, double d, byte e, short f, bool g, char h) { return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + (g ? 7 : 0) + h; }
    [MethodImpl(Keep)] public static long Longs(long a, int b, long c, ulong d) { return a + b * 2 + c * 3 + (long)d * 4; }
    [MethodImpl(Keep)] public static One Single(One a, int b) { a.a += b; return a; }
    [MethodImpl(Keep)] public static OneDouble Double(OneDouble a, int b) { a.a += b; return a; }
    [MethodImpl(Keep)] public static Three Bytes(Three a, int b) { a.a += (byte)b; a.c += (byte)b; return a; }
    [MethodImpl(Keep)] public static Vector2 Two(Vector2 a, Vector2 b) { return new Vector2(a.x + b.x, a.y * b.y); }
    [MethodImpl(Keep)] public static Vector3 Cross(Vector3 a, float s, Vector3 b) { return new Vector3(a.x + b.x, a.y * s, a.z - b.z); }
    [MethodImpl(Keep)] public static Vector3 FromText(string text, Vector3 a, int n) { return new Vector3(text.Length + a.x, a.y, n); }
    [MethodImpl(Keep)] public static Big Large(int n, Big a, Big b) { a.a += b.a * n; a.b += b.b; a.c -= b.c; a.d += b.d; return a; }
    [MethodImpl(Keep)] public static Pair WithText(Pair a, string more) { a.a++; a.b += more; return a; }
    [MethodImpl(Keep)] public static Mood Mix(Mood a, bool flip) { return flip ? (a == Mood.Calm ? Mood.Angry : Mood.Calm) : a; }
    [MethodImpl(Keep)] public static bool Refs(ref int a, out Vector3 b, ref float c) { a *= 2; b = new Vector3(a, c, 1); return a > 5; }
    [MethodImpl(Keep)] public static int? Maybe(int? a, bool keep) { return keep ? a + 1 : null; }
    [MethodImpl(Keep)] public static object Boxed(object a) { return a is int ? (object)((int)a * 2) : a; }
    [MethodImpl(Keep)] public static string Join(string[] parts, string by) { return string.Join(by, parts); }
    [MethodImpl(Keep)] public static decimal Money(decimal a, int b) { return a * b; }
}

public class Weapon { public int power = 4; }

public class Player : MonoBehaviour {
    public static Weapon best = new Weapon { power = 9 };
    public Weapon weapon = new Weapon();
    public Player[] team = new Player[2];
    public static int alive = 3;
    public static readonly string Title = "测试 player";
    public const int Limit = 12;
    public int health = 100;
    public float speed = 2.5f;
    public Mood mood = Mood.Angry;
    public Vector3 home = new Vector3(1, 2, 3);
    public string nick = "Ann";
    public int[] scores = { 5, 6, 7 };
    public List<string> bag = new List<string> { "rope", "lamp" };
    public object anything = 41;
    public Player friend;
    public Counter counter;
    public Shape shape = new Square();
    public Box<string> box = new Box<string> { content = "first" };
    public int? maybe = 8;
    public int? none = null;
    public int? Maybe { get { return maybe; } set { maybe = value; } }
    public int? None { get { return none; } }
    public int Double { get { return health * 2; } set { health = value / 2; } }
    public int frames, caught, cleaned, finished;

    [MethodImpl(MethodImplOptions.NoInlining)] public int Hurt(int amount, Vector3 at) { health -= amount; return health; }
    [MethodImpl(MethodImplOptions.NoInlining)] public void Risky(int n) {
        finished = -1;
        if (n % 2 == 0) throw new ArgumentException("risky " + n);
        finished = n;
    }
    [MethodImpl(MethodImplOptions.NoInlining)] public int Guarded(int n) {
        try { Risky(n); return 1; }
        catch (ArgumentException) { ++caught; return 2; }
        finally { ++cleaned; }
    }
    [MethodImpl(MethodImplOptions.NoInlining)] public int Deep(int n) { return n == 0 ? 0 : 1 + Deep(n - 1); }
    [MethodImpl(MethodImplOptions.Synchronized | MethodImplOptions.NoInlining)] public int Locked(int n) { return n + 1; }

    // Called from a method with a name of its own, to test who the caller is said to be.
    [MethodImpl(MethodImplOptions.NoInlining)] void Beat() { counter.Add(1); Guarded(frames); }
    [MethodImpl(MethodImplOptions.NoInlining)] public void Update() { ++frames; Beat(); }
    [MethodImpl(MethodImplOptions.NoInlining)] public string Trace() { return Environment.StackTrace; }
    [MethodImpl(MethodImplOptions.NoInlining)] public string AskTrace() { return Trace() + "."; }
}

public static class Game {
    public static void Begin() {
        Player last = null;
        for (int i = 0; i < 3; ++i) last = new Player { name = "Player " + i, friend = last };
    }
    public static void Join(string name, int power) { new Player { name = name, weapon = new Weapon { power = power } }; }
    public static string Meet(Player a, object any, ref Player b, out string c, ref string d, out Vector3 v, ref int n) {
        string text = (a == null ? "nobody" : a.name) + (any == null ? "" : any.GetType().Name) + (b == null ? "nobody" : b.name) + d;
        b = a; c = "out"; d = d + "!"; v = new Vector3(1, 2, n); n *= 2;
        return text;
    }
    public static void Speak() {
        Debug.Log("tick 测试");
        Debug.LogWarningFormat("{0} of {1}", 3, "warning");
        Debug.LogException(new ArgumentException("loud"));
    }
    // Calls everything in Abi from compiled code and writes down what came back.
    public static string Everything() {
        var s = new StringBuilder();
        var three = new Three { a = 1, b = 2, c = 3 };
        var big = new Big { a = 1L << 40, b = 2, c = 3, d = 4.5f };
        int n = 3; float f = 0.5f; Vector3 v;
        s.Append(Abi.Floats(1, 2, 3, 4, 5, 6)).Append(' ').Append(Abi.Mixed(1, 2.5f, -3, 4.25, 5, -6, true, 'A')).Append(' ');
        s.Append(Abi.Longs(1L << 33, -2, 3, 4)).Append(' ').Append(Abi.Single(new One { a = 1.5f }, 2).a).Append(' ');
        s.Append(Abi.Double(new OneDouble { a = 1.25 }, 2).a).Append(' ');
        three = Abi.Bytes(three, 4); s.Append(three.a).Append(three.b).Append(three.c).Append(' ');
        Text(s, Abi.Two(new Vector2(1, 2), new Vector2(3, 4))); Text(s, Abi.Cross(new Vector3(1, 2, 3), 1.5f, new Vector3(4, 5, 6)));
        Text(s, Abi.FromText("four", new Vector3(1, 2, 3), 9));
        big = Abi.Large(2, big, big); s.Append(big.a).Append(' ').Append(big.b).Append(' ').Append(big.c).Append(' ').Append(big.d).Append(' ');
        var pair = Abi.WithText(new Pair { a = 1, b = "x" }, "y"); s.Append(pair.a).Append(pair.b).Append(' ');
        s.Append(Abi.Mix(Mood.Calm, true)).Append(' ').Append(Abi.Refs(ref n, out v, ref f)).Append(n).Append(' '); Text(s, v);
        s.Append(Abi.Maybe(4, true)).Append(Abi.Maybe(4, false) == null).Append(Abi.Maybe(null, true) == null).Append(' ');
        s.Append(Abi.Boxed(21)).Append(Abi.Boxed("s")).Append(' ').Append(Abi.Join(new[] { "a", "b" }, "-")).Append(' ').Append(Abi.Money(1.5m, 3));
        var c = new Counter { value = 2, scale = 0.5f };
        s.Append(' ').Append(c.Add(5)).Append(' '); Text(s, c.Spread(2));
        var u = Abi.Overlap(new Union { whole = 5, late = 7 }, 2); s.Append(u.whole).Append(u.late).Append(' ');
        var tight = Abi.Packed(2, new Tight { a = 1, b = 0.5, c = 3 }); s.Append(tight.a).Append(tight.b).Append(tight.c).Append(' ');
        s.Append(Abi.Wide(new Padded { a = 1 }, "abc").a).Append(' ').Append(Abi.Nested("n", Outer.Of(3, "in"), 9).Show()).Append(' ');
        s.Append(Abi.Later(new DateTime(2020, 1, 2), TimeSpan.FromDays(3)).Day).Append(' ').Append(Abi.Generic(new KeyValuePair<string, double>("k", 1.5), 2).Value).Append(' ');
        var box = new Box<string> { content = "old" }; s.Append(box.Swap("new")).Append(box.content);
        return s.ToString();
    }
    static void Text(StringBuilder s, Vector2 v) { s.Append(v.x).Append(',').Append(v.y).Append(' '); }
    static void Text(StringBuilder s, Vector3 v) { s.Append(v.x).Append(',').Append(v.y).Append(',').Append(v.z).Append(' '); }

    // Exceptions, garbage collections and calls on several threads at once. Returns the number of wrong results.
    public static int Storm(int rounds) {
        int wrong = 0;
        string expected = Everything();
        var threads = new List<Thread>();
        for (int t = 0; t < 4; ++t) {
            var thread = new Thread(() => {
                var player = new Player { name = "worker" };
                for (int i = 0; i < rounds; ++i) {
                    if (player.Guarded(i) != (i % 2 == 0 ? 2 : 1) || player.cleaned != i + 1 || player.Deep(20) != 20) Interlocked.Increment(ref wrong);
                    if (i % 20 == 0 && Everything() != expected) Interlocked.Increment(ref wrong);
                    if (i % 50 == 0) GC.Collect();
                }
            });
            threads.Add(thread);
            thread.Start();
        }
        foreach (var t in threads) t.Join();
        return wrong;
    }
    public static double Speed(int rounds) {
        var from = DateTime.UtcNow;
        var counter = new Counter();
        for (int i = 0; i < rounds; ++i) counter.Add(1);
        return (DateTime.UtcNow - from).TotalMilliseconds;
    }
}
