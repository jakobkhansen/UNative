using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using UnityEngine;

namespace CotlAndroid
{
    public sealed class GraphicsDiagnostics : MonoBehaviour
    {
        readonly List<Action> restore = new List<Action>();
        string commandPath;
        string resultPath;
        float nextCheck;

        void Start()
        {
            var directory = Application.persistentDataPath;
            if (!File.Exists(Path.Combine(directory, "graphics-diagnostics")))
            {
                enabled = false;
                return;
            }
            commandPath = Path.Combine(directory, "graphics-command.txt");
            resultPath = Path.Combine(directory, "graphics-result.txt");
        }

        void Update()
        {
            if (Time.unscaledTime < nextCheck) return;
            nextCheck = Time.unscaledTime + 0.25f;
            if (!File.Exists(commandPath)) return;
            try
            {
                var command = File.ReadAllText(commandPath).Trim().Split(new[] { ' ', '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
                File.Delete(commandPath);
                string result;
                if (command.Length == 1 && command[0] == "list") result = Cameras();
                else if (command.Length == 1 && command[0] == "sprites") result = Sprites();
                else if (command.Length == 2 && command[0] == "only-sprites") result = OnlySprites(command[1]);
                else if (command.Length == 1 && command[0] == "restore")
                {
                    Restore();
                    result = "Restored diagnostic changes";
                }
                else if (command.Length == 2 && command[0] == "find")
                    result = Find(command[1]);
                else if (command.Length == 4 && command[0] == "set")
                    result = Set(command[1], command[2], command[3]);
                else if (command.Length == 4 && command[0] == "set-static")
                    result = SetStatic(command[1], command[2], command[3]);
                else if ((command.Length == 3 || command.Length == 4) && command[0] == "call")
                    result = Call(command[1], command[2], command.Length == 4 ? command[3] : null);
                else throw new ArgumentException("Expected list, sprites, find <type>, only-sprites <ids|none>, restore, set <type> <member.path> <value>, set-static <type> <member> <value>, or call <type> <method> [value]");
                File.WriteAllText(resultPath, result);
                Debug.Log("CotlGraphics: " + result);
            }
            catch (Exception e)
            {
                Debug.LogError("CotlGraphics: " + e);
                File.WriteAllText(resultPath, "ERROR: " + e);
            }
        }

        static string Cameras()
        {
            var report = new StringBuilder();
            report.Append("quality ").Append(QualitySettings.names[QualitySettings.GetQualityLevel()])
                .Append(" aa=").Append(QualitySettings.antiAliasing)
                .Append(" aniso=").Append(QualitySettings.anisotropicFiltering)
                .Append(" shadows=").Append(QualitySettings.shadows)
                .Append(" pixelLights=").Append(QualitySettings.pixelLightCount)
                .Append(" lodBias=").Append(QualitySettings.lodBias.ToString(CultureInfo.InvariantCulture))
                .Append(" textureLimit=").Append(QualitySettings.globalTextureMipmapLimit)
                .Append(" softParticles=").Append(QualitySettings.softParticles)
                .AppendLine();
            foreach (var camera in Camera.allCameras)
            {
                report.Append(camera.name).Append(' ').Append(camera.pixelWidth).Append('x').Append(camera.pixelHeight)
                    .Append(" depth=").Append(camera.depthTextureMode)
                    .Append(" hdr=").Append(camera.allowHDR)
                    .Append(" msaa=").Append(camera.allowMSAA)
                    .Append(" path=").Append(camera.actualRenderingPath)
                    .Append(" target=").Append(camera.targetTexture ? camera.targetTexture.format.ToString() : "screen")
                    .AppendLine();
                foreach (var component in camera.GetComponents<Behaviour>())
                {
                    report.Append("  ").Append(component.GetType().FullName).Append(" enabled=").Append(component.enabled);
                    foreach (var field in component.GetType().GetFields(BindingFlags.Instance | BindingFlags.Public))
                        if (field.FieldType == typeof(bool))
                            report.Append(" ").Append(field.Name).Append("=").Append(field.GetValue(component));
                    report.AppendLine();
                }
            }
            return report.ToString();
        }

        static string Sprites()
        {
            var report = new StringBuilder();
            foreach (var sprite in Resources.FindObjectsOfTypeAll<SpriteRenderer>())
            {
                if (!sprite.gameObject.scene.IsValid() || !sprite.gameObject.activeInHierarchy || !sprite.enabled) continue;
                var material = sprite.sharedMaterial;
                report.Append(sprite.GetInstanceID()).Append(" ").Append(sprite.name)
                    .Append(" visible=").Append(sprite.isVisible)
                    .Append(" shader=").Append(material ? material.shader.name : "(none)")
                    .Append(" instancing=").Append(material && material.enableInstancing);
                if (sprite.sprite)
                    report.Append(" sprite=").Append(sprite.sprite.name).Append(" texture=")
                        .Append(sprite.sprite.texture.name).Append(" format=").Append(sprite.sprite.texture.format);
                report.AppendLine();
            }
            return report.ToString();
        }

        string OnlySprites(string ids)
        {
            var selected = new HashSet<int>();
            if (ids != "none")
                foreach (var id in ids.Split(',')) selected.Add(int.Parse(id));
            int changed = 0;
            foreach (var sprite in Resources.FindObjectsOfTypeAll<SpriteRenderer>())
            {
                if (!sprite.gameObject.scene.IsValid() || !sprite.gameObject.activeInHierarchy) continue;
                bool previous = sprite.enabled;
                restore.Add(() => { if (sprite) sprite.enabled = previous; });
                sprite.enabled = selected.Contains(sprite.GetInstanceID());
                changed++;
            }
            return "Selected " + selected.Count + " sprites from " + changed;
        }

        static string Find(string typeName)
        {
            var type = FindType(typeName);
            var colorProperty = type.GetProperty("color", typeof(Color));
            var report = new StringBuilder();
            int total = 0, active = 0;
            var corners = new Vector3[4];
            foreach (var target in Resources.FindObjectsOfTypeAll(type))
            {
                if (!(target is Component component) || !component.gameObject.scene.IsValid()) continue;
                total++;
                if (!component.gameObject.activeInHierarchy || (component is Behaviour behaviour && !behaviour.enabled)) continue;
                active++;
                var path = new StringBuilder(component.name);
                for (var parent = component.transform.parent; parent != null; parent = parent.parent) path.Insert(0, parent.name + "/");
                report.Append(path);
                var renderer = component.GetComponent<CanvasRenderer>();
                if (renderer != null)
                    report.Append(" alpha=").Append(renderer.GetAlpha().ToString("0.###", CultureInfo.InvariantCulture))
                        .Append(" inherited=").Append(renderer.GetInheritedAlpha().ToString("0.###", CultureInfo.InvariantCulture))
                        .Append(" cull=").Append(renderer.cull);
                if (colorProperty != null)
                    report.Append(" color.a=").Append(((Color)colorProperty.GetValue(component)).a.ToString("0.###", CultureInfo.InvariantCulture));
                var canvas = component.GetComponentInParent<Canvas>();
                report.Append(" canvas=").Append(canvas == null ? "none" : canvas.name + "/" + canvas.enabled + "/root " + canvas.rootCanvas.enabled + "/" + canvas.renderMode);
                if (component.transform is RectTransform rect)
                {
                    rect.GetWorldCorners(corners);
                    report.Append(" corners=").Append(corners[0].ToString("F0")).Append("..").Append(corners[2].ToString("F0"));
                }
                if (colorProperty != null)
                    report.Append(" visible=").Append(TranslucentBlur.Visible(component, (Color)colorProperty.GetValue(component)));
                report.AppendLine();
            }
            return active + " active of " + total + " " + typeName + "\n" + report;
        }

        static Type FindType(string typeName)
        {
            foreach (var assembly in AppDomain.CurrentDomain.GetAssemblies())
            {
                var type = assembly.GetType(typeName);
                if (type != null) return type;
            }
            throw new TypeLoadException(typeName);
        }

        static object Parse(Type type, string text)
        {
            if (type.IsEnum) return Enum.Parse(type, text, true);
            return Convert.ChangeType(text, type, CultureInfo.InvariantCulture);
        }

        string Set(string typeName, string path, string text)
        {
            var type = FindType(typeName);
            int changed = 0;
            object shown = null;
            foreach (var target in Resources.FindObjectsOfTypeAll(type))
            {
                if (target is Component component && !component.gameObject.scene.IsValid()) continue;
                object owner = target;
                var parts = path.Split('.');
                for (int i = 0; i < parts.Length - 1; i++)
                {
                    var field = owner.GetType().GetField(parts[i], BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
                    owner = field != null ? field.GetValue(owner) : owner.GetType().GetProperty(parts[i])?.GetValue(owner);
                    if (owner == null || owner.GetType().IsValueType)
                        throw new InvalidOperationException("Cannot traverse " + path);
                }
                var last = parts[parts.Length - 1];
                var member = owner.GetType().GetField(last, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
                var property = member == null ? owner.GetType().GetProperty(last) : null;
                if (member == null && property == null) throw new MissingMemberException(owner.GetType().FullName, last);
                var value = Parse(member != null ? member.FieldType : property.PropertyType, text);
                object previous = member != null ? member.GetValue(owner) : property.GetValue(owner);
                Action<object> write = state =>
                {
                    if (owner is UnityEngine.Object obj && !obj) return;
                    if (member != null) member.SetValue(owner, state);
                    else property.SetValue(owner, state);
                };
                restore.Add(() => write(previous));
                write(value);
                shown = value;
                changed++;
            }
            if (changed == 0) throw new InvalidOperationException("No instances of " + typeName);
            return "Changed " + changed + " instances: " + typeName + "." + path + "=" + shown;
        }

        string SetStatic(string typeName, string name, string text)
        {
            var type = FindType(typeName);
            const BindingFlags flags = BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
            var field = type.GetField(name, flags);
            var property = field == null ? type.GetProperty(name, flags) : null;
            if (field == null && property == null) throw new MissingMemberException(typeName, name);
            var value = Parse(field != null ? field.FieldType : property.PropertyType, text);
            object previous = field != null ? field.GetValue(null) : property.GetValue(null);
            Action<object> write = state =>
            {
                if (field != null) field.SetValue(null, state);
                else property.SetValue(null, state);
            };
            restore.Add(() => write(previous));
            write(value);
            return "Changed " + typeName + "." + name + " from " + previous + " to " + value;
        }

        static string Call(string typeName, string name, string text)
        {
            var type = FindType(typeName);
            const BindingFlags flags = BindingFlags.Static | BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            int arity = text == null ? 0 : 1;
            var method = type.GetMethods(flags).FirstOrDefault(m => m.Name == name && m.GetParameters().Length == arity);
            if (method == null) throw new MissingMethodException(typeName, name);
            object target = null;
            if (!method.IsStatic)
            {
                var singleton = type.GetFields(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic)
                    .FirstOrDefault(f => f.FieldType == type);
                target = singleton?.GetValue(null) ?? throw new InvalidOperationException(typeName + " has no static instance");
            }
            var arguments = arity == 0 ? new object[0] : new[] { Parse(method.GetParameters()[0].ParameterType, text) };
            var result = method.Invoke(target, arguments);
            return "Called " + typeName + "." + name + "(" + text + ")" + (method.ReturnType == typeof(void) ? "" : " = " + result) +
                "; restore does not undo calls";
        }

        void Restore()
        {
            for (int i = restore.Count - 1; i >= 0; i--) restore[i]();
            restore.Clear();
        }

        void OnDestroy()
        {
            try { Restore(); }
            catch (Exception e) { Debug.LogError("CotlGraphics restore: " + e); }
        }
    }
}
