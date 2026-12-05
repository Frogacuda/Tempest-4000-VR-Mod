using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

internal sealed class ShortcutField
{
    internal readonly string Name;
    internal object Value;

    internal ShortcutField(string name, object value)
    {
        Name = name;
        Value = value;
    }
}

internal static class ShortcutFile
{
    private static readonly Encoding Utf8 = new UTF8Encoding(false, true);

    internal static byte[] Update(byte[] previous, string name, string target, string icon)
    {
        var entries = Read(previous);
        var quoted = Quote(target);
        var entry = entries.Select(field => (List<ShortcutField>)field.Value).SingleOrDefault(fields =>
            string.Equals((string)Get(fields, "Exe"), quoted, StringComparison.OrdinalIgnoreCase));
        if (entry == null)
        {
            entry = new List<ShortcutField>();
            uint id = ShortcutId(quoted + name);
            if (entries.Any(field => Equals(Get((List<ShortcutField>)field.Value, "appid"), unchecked((int)id))))
                throw new InvalidDataException("The Steam shortcut ID is already in use.");
            int index = 0;
            while (entries.Any(field => field.Name == index.ToString())) index++;
            entries.Add(new ShortcutField(index.ToString(), entry));
            Put(entry, "appid", unchecked((int)id));
            Put(entry, "ShortcutPath", "");
            Put(entry, "IsHidden", 0);
            Put(entry, "AllowDesktopConfig", 1);
            Put(entry, "AllowOverlay", 1);
            Put(entry, "Devkit", 0);
            Put(entry, "DevkitGameID", "");
            Put(entry, "LastPlayTime", 0);
            Put(entry, "tags", new List<ShortcutField>());
        }
        Put(entry, "AppName", name);
        Put(entry, "Exe", quoted);
        Put(entry, "StartDir", Quote(Path.GetDirectoryName(target)));
        Put(entry, "icon", icon);
        Put(entry, "LaunchOptions", "--launch-vr");
        Put(entry, "openvr", 1);
        return Write(entries);
    }

    internal static List<ShortcutField> Read(byte[] data)
    {
        if (data == null) return new List<ShortcutField>();
        using (var stream = new MemoryStream(data))
        using (var reader = new BinaryReader(stream))
        {
            if (reader.ReadByte() != 0 || GetString(reader) != "shortcuts")
                throw new InvalidDataException("Steam's shortcut file has an unknown header.");
            var entries = ReadFields(reader, 0);
            if (reader.ReadByte() != 8 || stream.Position != stream.Length ||
                entries.Any(field => !(field.Value is List<ShortcutField>)))
                throw new InvalidDataException("Steam's shortcut file has an unexpected structure.");
            return entries;
        }
    }

    internal static byte[] Write(List<ShortcutField> entries)
    {
        using (var stream = new MemoryStream())
        using (var writer = new BinaryWriter(stream))
        {
            writer.Write((byte)0);
            SetString(writer, "shortcuts");
            WriteFields(writer, entries);
            writer.Write((byte)8);
            return stream.ToArray();
        }
    }

    internal static object Get(List<ShortcutField> fields, string name)
    {
        var field = fields.FirstOrDefault(item => string.Equals(item.Name, name, StringComparison.OrdinalIgnoreCase));
        return field == null ? null : field.Value;
    }

    private static void Put(List<ShortcutField> fields, string name, object value)
    {
        var field = fields.FirstOrDefault(item => string.Equals(item.Name, name, StringComparison.OrdinalIgnoreCase));
        if (field == null) fields.Add(new ShortcutField(name, value));
        else field.Value = value;
    }

    private static List<ShortcutField> ReadFields(BinaryReader reader, int depth)
    {
        if (depth > 16) throw new InvalidDataException("Steam shortcut nesting is too deep.");
        var fields = new List<ShortcutField>();
        for (byte type = reader.ReadByte(); type != 8; type = reader.ReadByte())
        {
            string name = GetString(reader);
            object value;
            switch (type)
            {
                case 0: value = ReadFields(reader, depth + 1); break;
                case 1: value = GetString(reader); break;
                case 2: value = reader.ReadInt32(); break;
                case 7: value = reader.ReadUInt64(); break;
                default: throw new InvalidDataException("Steam shortcut field type is unsupported: " + type);
            }
            fields.Add(new ShortcutField(name, value));
        }
        return fields;
    }

    private static void WriteFields(BinaryWriter writer, List<ShortcutField> fields)
    {
        foreach (var field in fields)
        {
            if (field.Value is List<ShortcutField>)
            {
                writer.Write((byte)0);
                SetString(writer, field.Name);
                WriteFields(writer, (List<ShortcutField>)field.Value);
            }
            else if (field.Value is string)
            {
                writer.Write((byte)1);
                SetString(writer, field.Name);
                SetString(writer, (string)field.Value);
            }
            else if (field.Value is int)
            {
                writer.Write((byte)2);
                SetString(writer, field.Name);
                writer.Write((int)field.Value);
            }
            else
            {
                writer.Write((byte)7);
                SetString(writer, field.Name);
                writer.Write((ulong)field.Value);
            }
        }
        writer.Write((byte)8);
    }

    private static string GetString(BinaryReader reader)
    {
        var bytes = new List<byte>();
        for (byte value = reader.ReadByte(); value != 0; value = reader.ReadByte()) bytes.Add(value);
        return Utf8.GetString(bytes.ToArray());
    }

    private static void SetString(BinaryWriter writer, string value)
    {
        writer.Write(Utf8.GetBytes(value));
        writer.Write((byte)0);
    }

    private static string Quote(string path) { return "\"" + path + "\""; }

    private static uint ShortcutId(string label)
    {
        uint crc = 0xffffffff;
        foreach (byte value in Utf8.GetBytes(label))
        {
            crc ^= value;
            for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ ((crc & 1) == 0 ? 0u : 0xedb88320u);
        }
        return (~crc) | 0x80000000u;
    }
}
