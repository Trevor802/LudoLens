// Makes an AssetBundle for LudoLens out of prefabs, models, pictures, sounds and other assets.
// Put this file into a folder named Editor inside Assets of a Unity project. Then select the assets in the Project window
// and choose "Build LudoLens Bundle" in the menu that the right mouse button opens.
// The Unity version should be that of the game, or a little older. See docs/scripting.md.
using System.IO;
using System.Linq;
using UnityEditor;
using UnityEngine;

public static class LudoLensBundle
{
    const string Menu = "Assets/Build LudoLens Bundle";

    static string[] Chosen()
    {
        return Selection.assetGUIDs.Select(AssetDatabase.GUIDToAssetPath)
            .Where(p => !AssetDatabase.IsValidFolder(p) && !p.EndsWith(".unity") && !p.EndsWith(".cs")).ToArray();
    }

    [MenuItem(Menu, true)]
    static bool CanBuild() { return Chosen().Length > 0; }

    [MenuItem(Menu)]
    static void Build()
    {
        var assets = Chosen();
        var file = EditorUtility.SaveFilePanel("Build LudoLens Bundle", "", Path.GetFileNameWithoutExtension(assets[0]).ToLowerInvariant(), "bundle");
        if (string.IsNullOrEmpty(file)) return;
        if (Build(assets, file)) EditorUtility.RevealInFinder(file);
        else EditorUtility.DisplayDialog("LudoLens", "The bundle could not be made. The Console window says why.", "OK");
    }

    public static bool Build(string[] assets, string file)
    {
        // Unity knows a bundle by its name and its main file by a name made from that, and does not open two with the same.
        var name = Path.GetFileName(file).ToLowerInvariant();
        var folder = Path.Combine("Temp", "LudoLensBundle");
        Directory.CreateDirectory(folder);
        var build = new AssetBundleBuild { assetBundleName = name, assetNames = assets };
        // Games for 32 and 64 bits open the same file.
        var made = BuildPipeline.BuildAssetBundles(folder, new[] { build },
            BuildAssetBundleOptions.ChunkBasedCompression | BuildAssetBundleOptions.ForceRebuildAssetBundle, BuildTarget.StandaloneWindows64);
        if (made == null) return false;
        File.Copy(Path.Combine(folder, name), file, true);
        Debug.Log("Made " + file + " with Unity " + Application.unityVersion + ": " + string.Join(", ", assets));
        return true;
    }
}
