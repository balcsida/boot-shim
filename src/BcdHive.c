#include "BcdHive.h"

// Registry hive layout (Windows NT registry file format). Cell offsets count
// from the first hive bin, right after the 4 KB base block; every cell starts
// with its size, negative while the cell is in use.
#define HIVE_BINS               0x1000
#define HIVE_NONE               0xFFFFFFFF

#define BASE_SEQUENCE_1         0x04
#define BASE_SEQUENCE_2         0x08
#define BASE_MAJOR              0x14
#define BASE_TYPE               0x1C
#define BASE_FORMAT             0x20
#define BASE_ROOT               0x24
#define BASE_BINS_SIZE          0x28
#define BASE_CHECKSUM           0x1FC

#define KEY_FLAGS               0x02
#define KEY_SUBKEY_COUNT        0x14
#define KEY_SUBKEY_LIST         0x1C
#define KEY_VALUE_COUNT         0x24
#define KEY_VALUE_LIST          0x28
#define KEY_NAME_LENGTH         0x48
#define KEY_NAME                0x4C
#define KEY_NAME_ASCII          0x0020

#define VALUE_NAME_LENGTH       0x02
#define VALUE_DATA_SIZE         0x04
#define VALUE_DATA              0x08
#define VALUE_TYPE              0x0C
#define VALUE_FLAGS             0x10
#define VALUE_NAME              0x14
#define VALUE_NAME_ASCII        0x0001

#define REG_BINARY              3

// An index list (ri) holds leaf lists, never other index lists
#define HIVE_MAX_LIST_DEPTH     1
// List entries looked at in all, so that a damaged hive cannot keep the
// search going for long. A BCD store has a few hundred keys.
#define HIVE_MAX_VISITS         100000

typedef struct _HIVE {
	UINT8* Data;
	// End of the hive bins within Data
	UINTN End;
	UINTN VisitsLeft;
} HIVE;

static UINT16 Read16(CONST UINT8* Bytes)
{
	return (UINT16) (Bytes[0] | (Bytes[1] << 8));
}

static UINT32 Read32(CONST UINT8* Bytes)
{
	return (UINT32) Bytes[0] | ((UINT32) Bytes[1] << 8) | ((UINT32) Bytes[2] << 16) | ((UINT32) Bytes[3] << 24);
}

static UINT64 Read64(CONST UINT8* Bytes)
{
	return (UINT64) Read32(Bytes) | ((UINT64) Read32(Bytes + 4) << 32);
}

// The data of the cell in use at Offset, and how long it is. NULL when the
// offset or the cell does not check out.
static UINT8* Cell(HIVE* Hive, UINT32 Offset, UINTN* Length)
{
	UINTN Start;
	UINT32 Raw;
	UINT32 Size;

	if (Offset == HIVE_NONE || (UINTN) Offset >= Hive->End - HIVE_BINS) return NULL;

	Start = HIVE_BINS + (UINTN) Offset;
	if (Hive->End - Start < 4) return NULL;

	Raw = Read32(Hive->Data + Start);
	if ((Raw & 0x80000000) == 0) return NULL;

	Size = 0 - Raw;
	if (Size < 8 || Size > Hive->End - Start) return NULL;

	*Length = Size - 4;
	return Hive->Data + Start + 4;
}

static CHAR8 Lower(CHAR8 Char)
{
	return Char >= 'A' && Char <= 'Z' ? (CHAR8) (Char - 'A' + 'a') : Char;
}

// Registry names compare without regard to case. A name is stored as ASCII
// or as UTF-16.
static BOOLEAN NameIs(CONST UINT8* Name, UINTN Length, BOOLEAN Ascii, CONST CHAR8* Wanted)
{
	UINTN WantedLength = 0;

	while (Wanted[WantedLength] != 0) WantedLength++;

	if (Ascii)
	{
		if (Length != WantedLength) return FALSE;

		for (UINTN Index = 0; Index < WantedLength; Index++)
		{
			if (Lower((CHAR8) Name[Index]) != Lower(Wanted[Index])) return FALSE;
		}
	}
	else
	{
		if (Length != 2 * WantedLength) return FALSE;

		for (UINTN Index = 0; Index < WantedLength; Index++)
		{
			if (Name[2 * Index + 1] != 0 || Lower((CHAR8) Name[2 * Index]) != Lower(Wanted[Index])) return FALSE;
		}
	}

	return TRUE;
}

static UINT8* KeyNode(HIVE* Hive, UINT32 Offset, UINTN* Length)
{
	UINT8* Key = Cell(Hive, Offset, Length);

	if (Key == NULL || *Length < KEY_NAME || Key[0] != 'n' || Key[1] != 'k') return NULL;
	return Key;
}

static BOOLEAN KeyNameIs(HIVE* Hive, UINT32 Offset, CONST CHAR8* Name)
{
	UINTN Length;
	UINT8* Key = KeyNode(Hive, Offset, &Length);
	UINTN NameLength;

	if (Key == NULL) return FALSE;

	NameLength = Read16(Key + KEY_NAME_LENGTH);
	if (NameLength > Length - KEY_NAME) return FALSE;

	return NameIs(Key + KEY_NAME, NameLength, (Read16(Key + KEY_FLAGS) & KEY_NAME_ASCII) != 0, Name);
}

// Looks through a subkey list: lf and lh (offset and hash), li (offsets), or
// ri (offsets of other lists)
static UINT32 SearchList(HIVE* Hive, UINT32 ListOffset, CONST CHAR8* Name, UINTN Depth)
{
	UINTN Length;
	UINT8* List = Cell(Hive, ListOffset, &Length);
	UINTN Count;
	UINTN Stride;
	BOOLEAN Index;

	if (List == NULL || Length < 4 || Depth > HIVE_MAX_LIST_DEPTH) return HIVE_NONE;

	if (List[0] == 'l' && (List[1] == 'f' || List[1] == 'h'))
	{
		Stride = 8;
		Index = FALSE;
	}
	else if (List[0] == 'l' && List[1] == 'i')
	{
		Stride = 4;
		Index = FALSE;
	}
	else if (List[0] == 'r' && List[1] == 'i')
	{
		Stride = 4;
		Index = TRUE;
	}
	else
	{
		return HIVE_NONE;
	}

	Count = Read16(List + 2);
	if (Count > (Length - 4) / Stride) return HIVE_NONE;

	for (UINTN Item = 0; Item < Count; Item++)
	{
		UINT32 Offset = Read32(List + 4 + Item * Stride);

		if (Hive->VisitsLeft == 0) return HIVE_NONE;
		Hive->VisitsLeft--;

		if (Index)
		{
			Offset = SearchList(Hive, Offset, Name, Depth + 1);
			if (Offset != HIVE_NONE) return Offset;
		}
		else if (KeyNameIs(Hive, Offset, Name))
		{
			return Offset;
		}
	}

	return HIVE_NONE;
}

static UINT32 Subkey(HIVE* Hive, UINT32 KeyOffset, CONST CHAR8* Name)
{
	UINTN Length;
	UINT8* Key = KeyNode(Hive, KeyOffset, &Length);

	if (Key == NULL || Read32(Key + KEY_SUBKEY_COUNT) == 0) return HIVE_NONE;

	return SearchList(Hive, Read32(Key + KEY_SUBKEY_LIST), Name, 0);
}

// The value cell (vk) called Name of a key
static UINT8* FindValue(HIVE* Hive, UINT32 KeyOffset, CONST CHAR8* Name)
{
	UINTN Length;
	UINT8* Key = KeyNode(Hive, KeyOffset, &Length);
	UINT8* List;
	UINTN ListLength;
	UINT32 Count;

	if (Key == NULL) return NULL;

	Count = Read32(Key + KEY_VALUE_COUNT);
	if (Count == 0) return NULL;

	List = Cell(Hive, Read32(Key + KEY_VALUE_LIST), &ListLength);
	if (List == NULL || Count > ListLength / 4) return NULL;

	for (UINT32 Item = 0; Item < Count; Item++)
	{
		UINTN ValueLength;
		UINT8* ValueNode = Cell(Hive, Read32(List + 4 * Item), &ValueLength);
		UINTN NameLength;

		if (ValueNode == NULL || ValueLength < VALUE_NAME || ValueNode[0] != 'v' || ValueNode[1] != 'k') continue;

		NameLength = Read16(ValueNode + VALUE_NAME_LENGTH);
		if (NameLength > ValueLength - VALUE_NAME) continue;

		if (NameIs(ValueNode + VALUE_NAME, NameLength, (Read16(ValueNode + VALUE_FLAGS) & VALUE_NAME_ASCII) != 0, Name))
		{
			return ValueNode;
		}
	}

	return NULL;
}

EFI_STATUS BcdHiveFindInteger(
	UINT8* Data,
	UINTN Size,
	CONST CHAR8* Object,
	UINT32 Element,
	UINT64* Value,
	UINTN* Offset
)
{
	HIVE Hive;
	UINT32 Checksum = 0;
	UINT32 BinsSize;
	UINT32 Key;
	CHAR8 ElementName[9];
	UINT8* ValueNode;
	UINT8* Bytes;
	UINTN Length;

	if (Data == NULL || Size < HIVE_BINS + 0x20) return EFI_VOLUME_CORRUPTED;
	if (Data[0] != 'r' || Data[1] != 'e' || Data[2] != 'g' || Data[3] != 'f') return EFI_VOLUME_CORRUPTED;

	for (UINTN Index = 0; Index < BASE_CHECKSUM / 4; Index++) Checksum ^= Read32(Data + 4 * Index);
	if (Checksum == 0xFFFFFFFF) Checksum = 0xFFFFFFFE;
	else if (Checksum == 0) Checksum = 1;
	if (Checksum != Read32(Data + BASE_CHECKSUM)) return EFI_CRC_ERROR;

	if (Read32(Data + BASE_SEQUENCE_1) != Read32(Data + BASE_SEQUENCE_2)) return EFI_NOT_READY;

	if (Read32(Data + BASE_MAJOR) != 1 || Read32(Data + BASE_TYPE) != 0 || Read32(Data + BASE_FORMAT) != 1)
	{
		return EFI_UNSUPPORTED;
	}

	Hive.Data = Data;
	Hive.End = Size;
	Hive.VisitsLeft = HIVE_MAX_VISITS;
	BinsSize = Read32(Data + BASE_BINS_SIZE);
	if ((UINTN) BinsSize < Size - HIVE_BINS) Hive.End = HIVE_BINS + (UINTN) BinsSize;

	// Element key names are the element type in 8 hex digits
	for (UINTN Digit = 0; Digit < 8; Digit++)
	{
		UINT32 Nibble = (Element >> (28 - 4 * Digit)) & 0xF;
		ElementName[Digit] = (CHAR8) (Nibble < 10 ? '0' + Nibble : 'a' + Nibble - 10);
	}
	ElementName[8] = 0;

	Key = Subkey(&Hive, Read32(Data + BASE_ROOT), (CONST CHAR8*) "Objects");
	Key = Subkey(&Hive, Key, Object);
	Key = Subkey(&Hive, Key, (CONST CHAR8*) "Elements");
	Key = Subkey(&Hive, Key, ElementName);

	ValueNode = FindValue(&Hive, Key, (CONST CHAR8*) "Element");
	if (ValueNode == NULL) return EFI_NOT_FOUND;

	// An integer: 8 bytes of REG_BINARY, too long to sit in the value cell
	if (Read32(ValueNode + VALUE_TYPE) != REG_BINARY || Read32(ValueNode + VALUE_DATA_SIZE) != 8)
	{
		return EFI_UNSUPPORTED;
	}

	Bytes = Cell(&Hive, Read32(ValueNode + VALUE_DATA), &Length);
	if (Bytes == NULL || Length < 8) return EFI_VOLUME_CORRUPTED;

	*Value = Read64(Bytes);
	*Offset = (UINTN) (Bytes - Data);
	return EFI_SUCCESS;
}
