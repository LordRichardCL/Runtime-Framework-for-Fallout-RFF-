#include "rff/Serialization.h"

namespace rff
{
	void BinaryWriter::Val(const Value& v)
	{
		U8(static_cast<std::uint8_t>(v.GetKind()));
		switch (v.GetKind()) {
		case Value::Kind::Int:
			I32(v.AsInt());
			break;
		case Value::Kind::Float:
			F32(v.AsFloat());
			break;
		case Value::Kind::String:
			Str(v.AsString());
			break;
		case Value::Kind::Form:
			U32(v.AsForm());
			break;
		default:
			break;
		}
	}

	bool BinaryReader::Val(Value& v, bool* formLost)
	{
		std::uint8_t kind;
		if (!U8(kind)) {
			return false;
		}
		switch (static_cast<Value::Kind>(kind)) {
		case Value::Kind::None:
			v = Value{};
			return true;
		case Value::Kind::Int:
			{
				std::int32_t i;
				if (!I32(i)) {
					return false;
				}
				v = Value(i);
				return true;
			}
		case Value::Kind::Float:
			{
				float f;
				if (!F32(f)) {
					return false;
				}
				v = Value(f);
				return true;
			}
		case Value::Kind::String:
			{
				std::string s;
				if (!Str(s)) {
					return false;
				}
				v = Value(std::move(s));
				return true;
			}
		case Value::Kind::Form:
			{
				std::uint32_t id;
				if (!U32(id)) {
					return false;
				}
				if (auto mapped = Remap(id)) {
					v = Value(FormRef{ *mapped });
				} else {
					v = Value{};
					if (formLost) {
						*formLost = true;
					}
				}
				return true;
			}
		default:
			return Fail();
		}
	}
}
