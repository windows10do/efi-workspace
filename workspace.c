
#include <Uefi.h>

#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>

#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/DevicePath.h>

#include <Guid/FileInfo.h>

#define MAX_FILES       128
#define MAX_NAME        260
#define MAX_PATH        512
#define MAX_TEXT        8192
#define VISIBLE_ROWS    14
#define EDITOR_ROWS     17

extern EFI_HANDLE gImageHandle;
EFI_GRAPHICS_OUTPUT_PROTOCOL *gGop;
EFI_SIMPLE_POINTER_PROTOCOL *gMouse;

EFI_HANDLE *gFsHandles;
UINTN gFsCount;
UINTN gFsIndex;

EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *gFs;
EFI_FILE_PROTOCOL *gRoot;

CHAR16 gPath[MAX_PATH];

typedef struct {
    CHAR16 Name[MAX_NAME];
    UINT64 Size;
    UINT64 Attributes;
} FILE_ENTRY;

FILE_ENTRY gFiles[MAX_FILES];

UINTN gFileCount = 0;
UINTN gSelected = 0;

INT32 gMouseX = 0;
INT32 gMouseY = 0;
BOOLEAN gLeftDown = FALSE;

UINTN gColumns = 80;
UINTN gRows = 25;

/* TEXT EDITOR */

CHAR16 gText[MAX_TEXT];
UINTN gTextLength = 0;
UINTN gCursor = 0;
UINTN gTopLine = 0;

CHAR16 gCurrentFile[MAX_NAME];

/* ------------------------------------------------ */
/* Utility                                           */
/* ------------------------------------------------ */

VOID SetColor(UINTN Color)
{
    gST->ConOut->SetAttribute(gST->ConOut, Color);
}

VOID ClearScreen(VOID)
{
    gST->ConOut->ClearScreen(gST->ConOut);
    gST->ConOut->SetCursorPosition(gST->ConOut, 0, 0);
}

VOID PutAt(UINTN X, UINTN Y, CHAR16 *Text)
{
    if (X >= gColumns || Y >= gRows)
        return;

    gST->ConOut->SetCursorPosition(gST->ConOut, X, Y);
    gST->ConOut->OutputString(gST->ConOut, Text);
}

EFI_STATUS GetKey(EFI_INPUT_KEY *Key)
{
    return gST->ConIn->ReadKeyStroke(gST->ConIn, Key);
}

/* Case-insensitive .efi extension check; avoids non-standard StriCmp. */
BOOLEAN IsEfiFile(CHAR16 *Name)
{
    UINTN Length;
    UINTN I;
    CHAR16 Character;
    CONST CHAR16 Extension[] = L".efi";

    if (Name == NULL)
        return FALSE;

    Length = StrLen(Name);

    if (Length < 4)
        return FALSE;

    for (I = 0; I < 4; I++) {
        Character = Name[Length - 4 + I];

        if (Character >= L'A' && Character <= L'Z')
            Character = (CHAR16)(Character - L'A' + L'a');

        if (Character != Extension[I])
            return FALSE;
    }

    return TRUE;
}

/* ------------------------------------------------ */
/* Filesystems                                       */
/* ------------------------------------------------ */

EFI_STATUS SelectFilesystem(UINTN Index)
{
    EFI_STATUS Status;

    if (Index >= gFsCount)
        return EFI_INVALID_PARAMETER;

    if (gRoot) {
        gRoot->Close(gRoot);
        gRoot = NULL;
    }

    Status = gBS->OpenProtocol(
        gFsHandles[Index],
        &gEfiSimpleFileSystemProtocolGuid,
        (VOID **)&gFs,
        gImageHandle,
        NULL,
        EFI_OPEN_PROTOCOL_GET_PROTOCOL
    );

    if (EFI_ERROR(Status))
        return Status;

    Status = gFs->OpenVolume(gFs, &gRoot);

    if (EFI_ERROR(Status))
        return Status;

    gFsIndex = Index;
    gPath[0] = 0;
    gSelected = 0;

    return EFI_SUCCESS;
}

EFI_STATUS RefreshFiles(VOID)
{
    EFI_FILE_PROTOCOL *Dir;
    EFI_FILE_INFO *Info;
    UINTN InfoSize;
    UINTN BufferSize = 4096;
    EFI_STATUS Status;

    gFileCount = 0;

    Status = gRoot->Open(
        gRoot,
        &Dir,
        gPath[0] ? gPath : L"\\",
        EFI_FILE_MODE_READ,
        0
    );

    if (EFI_ERROR(Status))
        return Status;

    Info = AllocateZeroPool(BufferSize);

    if (!Info) {
        Dir->Close(Dir);
        return EFI_OUT_OF_RESOURCES;
    }

    while (gFileCount < MAX_FILES) {
        InfoSize = BufferSize;

        Status = Dir->Read(
            Dir,
            &InfoSize,
            Info
        );

        if (EFI_ERROR(Status) || InfoSize == 0)
            break;

        if (!Info->FileName[0])
            continue;

        StrCpyS(
            gFiles[gFileCount].Name,
            MAX_NAME,
            Info->FileName
        );

        gFiles[gFileCount].Size = Info->FileSize;
        gFiles[gFileCount].Attributes = Info->Attribute;

        gFileCount++;
    }

    FreePool(Info);
    Dir->Close(Dir);

    return EFI_SUCCESS;
}

VOID MakeFullPath(CHAR16 *Name, CHAR16 *Output)
{
    Output[0] = 0;

    if (gPath[0]) {
        StrCpyS(Output, MAX_PATH, gPath);

        if (Output[StrLen(Output) - 1] != L'\\')
            StrCatS(Output, MAX_PATH, L"\\");

        StrCatS(Output, MAX_PATH, Name);
    } else {
        StrCpyS(Output, MAX_PATH, L"\\");
        StrCatS(Output, MAX_PATH, Name);
    }
}

VOID GoParent(VOID)
{
    UINTN Length = StrLen(gPath);

    if (!Length)
        return;

    while (Length > 0 && gPath[Length - 1] != L'\\')
        Length--;

    if (Length > 0)
        gPath[Length - 1] = 0;
    else
        gPath[0] = 0;

    gSelected = 0;
    RefreshFiles();
}

/* ------------------------------------------------ */
/* EFI launcher                                      */
/* ------------------------------------------------ */

EFI_STATUS LaunchEFI(CHAR16 *Name)
{
    EFI_STATUS Status;
    EFI_DEVICE_PATH_PROTOCOL *DevicePath;
    EFI_HANDLE NewImage;
    CHAR16 FullPath[MAX_PATH];

    MakeFullPath(Name, FullPath);

    DevicePath = FileDevicePath(
        gFsHandles[gFsIndex],
        FullPath
    );

    if (!DevicePath)
        return EFI_OUT_OF_RESOURCES;

    NewImage = NULL;

    Status = gBS->LoadImage(
        FALSE,
        gImageHandle,
        DevicePath,
        NULL,
        0,
        &NewImage
    );

    FreePool(DevicePath);

    if (EFI_ERROR(Status))
        return Status;

    ClearScreen();

    Status = gBS->StartImage(
        NewImage,
        NULL,
        NULL
    );

    gBS->UnloadImage(NewImage);

    return Status;
}

/* ------------------------------------------------ */
/* Text file loading                                 */
/* ------------------------------------------------ */

EFI_STATUS LoadText(CHAR16 *Name)
{
    EFI_FILE_PROTOCOL *File;
    EFI_FILE_INFO *Info;
    UINTN InfoSize = 0;
    UINTN ReadSize;
    UINT8 *Buffer;
    CHAR16 FullPath[MAX_PATH];
    EFI_STATUS Status;
    UINTN I;

    MakeFullPath(Name, FullPath);

    Status = gRoot->Open(
        gRoot,
        &File,
        FullPath,
        EFI_FILE_MODE_READ,
        0
    );

    if (EFI_ERROR(Status))
        return Status;

    Status = File->GetInfo(
        File,
        &gEfiFileInfoGuid,
        &InfoSize,
        NULL
    );

    if (Status != EFI_BUFFER_TOO_SMALL) {
        File->Close(File);
        return Status;
    }

    Info = AllocateZeroPool(InfoSize);

    if (!Info) {
        File->Close(File);
        return EFI_OUT_OF_RESOURCES;
    }

    Status = File->GetInfo(
        File,
        &gEfiFileInfoGuid,
        &InfoSize,
        Info
    );

    if (EFI_ERROR(Status)) {
        FreePool(Info);
        File->Close(File);
        return Status;
    }

    ReadSize = (UINTN)Info->FileSize;

    if (ReadSize > MAX_TEXT - 1)
        ReadSize = MAX_TEXT - 1;

    Buffer = AllocateZeroPool(MAX_TEXT);

    if (!Buffer) {
        FreePool(Info);
        File->Close(File);
        return EFI_OUT_OF_RESOURCES;
    }

    Status = File->Read(
        File,
        &ReadSize,
        Buffer
    );

    gTextLength = 0;

    if (!EFI_ERROR(Status)) {
        for (I = 0; I < ReadSize; I++) {
            if (Buffer[I] == '\r')
                continue;

            if (Buffer[I] == '\n')
                gText[gTextLength++] = L'\n';
            else if (Buffer[I] >= 32)
                gText[gTextLength++] = (CHAR16)Buffer[I];
            else
                gText[gTextLength++] = L' ';
        }
    }

    gText[gTextLength] = 0;
    gCursor = 0;
    gTopLine = 0;

    FreePool(Buffer);
    FreePool(Info);
    File->Close(File);

    return Status;
}

/* ------------------------------------------------ */
/* Text file saving                                  */
/* ------------------------------------------------ */

EFI_STATUS SaveText(CHAR16 *Name)
{
    EFI_FILE_PROTOCOL *File;
    EFI_FILE_INFO *Info;
    UINTN InfoSize = 0;
    UINTN WriteSize;
    UINT8 *Buffer;
    CHAR16 FullPath[MAX_PATH];
    EFI_STATUS Status;
    UINTN I;

    MakeFullPath(Name, FullPath);

    Status = gRoot->Open(
        gRoot,
        &File,
        FullPath,
        EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
        0
    );

    if (EFI_ERROR(Status))
        return Status;

    Status = File->GetInfo(
        File,
        &gEfiFileInfoGuid,
        &InfoSize,
        NULL
    );

    if (Status != EFI_BUFFER_TOO_SMALL) {
        File->Close(File);
        return Status;
    }

    Info = AllocateZeroPool(InfoSize);
    Buffer = AllocateZeroPool(MAX_TEXT);

    if (!Info || !Buffer) {
        if (Info) FreePool(Info);
        if (Buffer) FreePool(Buffer);
        File->Close(File);
        return EFI_OUT_OF_RESOURCES;
    }

    Status = File->GetInfo(
        File,
        &gEfiFileInfoGuid,
        &InfoSize,
        Info
    );

    if (EFI_ERROR(Status))
        goto ExitSave;

    for (I = 0; I < gTextLength; I++) {
        if (gText[I] < 128)
            Buffer[I] = (UINT8)gText[I];
        else
            Buffer[I] = '?';
    }

    Info->FileSize = 0;

    Status = File->SetInfo(
        File,
        &gEfiFileInfoGuid,
        InfoSize,
        Info
    );

    if (EFI_ERROR(Status))
        goto ExitSave;

    File->SetPosition(File, 0);

    WriteSize = gTextLength;

    Status = File->Write(
        File,
        &WriteSize,
        Buffer
    );

ExitSave:
    FreePool(Info);
    FreePool(Buffer);
    File->Close(File);

    return Status;
}

/* ------------------------------------------------ */
/* Cursor position calculations                      */
/* ------------------------------------------------ */

UINTN GetLineStart(UINTN Position)
{
    while (Position > 0 &&
           gText[Position - 1] != L'\n')
        Position--;

    return Position;
}

UINTN GetLineEnd(UINTN Position)
{
    while (Position < gTextLength &&
           gText[Position] != L'\n')
        Position++;

    return Position;
}

UINTN GetLineColumn(UINTN Position)
{
    return Position - GetLineStart(Position);
}

UINTN GetLineNumber(UINTN Position)
{
    UINTN Line = 0;
    UINTN I;

    for (I = 0; I < Position && I < gTextLength; I++) {
        if (gText[I] == L'\n')
            Line++;
    }

    return Line;
}

UINTN PositionFromLineColumn(UINTN Line, UINTN Column)
{
    UINTN Position = 0;
    UINTN CurrentLine = 0;
    UINTN End;

    while (Position < gTextLength &&
           CurrentLine < Line) {
        if (gText[Position] == L'\n')
            CurrentLine++;

        Position++;
    }

    End = GetLineEnd(Position);

    if (Position + Column > End)
        return End;

    return Position + Column;
}

VOID EnsureCursorVisible(VOID)
{
    UINTN Line = GetLineNumber(gCursor);

    if (Line < gTopLine)
        gTopLine = Line;

    if (Line >= gTopLine + EDITOR_ROWS)
        gTopLine = Line - EDITOR_ROWS + 1;
}

/* ------------------------------------------------ */
/* Text insertion and deletion                       */
/* ------------------------------------------------ */

VOID InsertCharacter(CHAR16 Character)
{
    if (gTextLength >= MAX_TEXT - 1)
        return;

    CopyMem(
        &gText[gCursor + 1],
        &gText[gCursor],
        (gTextLength - gCursor + 1) * sizeof(CHAR16)
    );

    gText[gCursor] = Character;

    gTextLength++;
    gCursor++;

    EnsureCursorVisible();
}

VOID DeleteBeforeCursor(VOID)
{
    if (gCursor == 0)
        return;

    CopyMem(
        &gText[gCursor - 1],
        &gText[gCursor],
        (gTextLength - gCursor + 1) * sizeof(CHAR16)
    );

    gCursor--;
    gTextLength--;
}

VOID DeleteAtCursor(VOID)
{
    if (gCursor >= gTextLength)
        return;

    CopyMem(
        &gText[gCursor],
        &gText[gCursor + 1],
        (gTextLength - gCursor) * sizeof(CHAR16)
    );

    gTextLength--;
}

VOID MoveVertical(INTN Direction)
{
    UINTN Column = GetLineColumn(gCursor);
    UINTN Line = GetLineNumber(gCursor);

    if (Direction < 0) {
        if (Line == 0)
            return;

        gCursor = PositionFromLineColumn(
            Line - 1,
            Column
        );
    } else {
        UINTN End = GetLineEnd(gCursor);

        if (End >= gTextLength)
            return;

        gCursor = PositionFromLineColumn(
            Line + 1,
            Column
        );
    }

    EnsureCursorVisible();
}

/* ------------------------------------------------ */
/* Editor drawing                                    */
/* ------------------------------------------------ */

VOID DrawEditor(VOID)
{
    UINTN Line;
    UINTN Position;
    UINTN X;
    UINTN Y;
    UINTN I;
    CHAR16 Output[2];

    ClearScreen();

    SetColor(EFI_WHITE | EFI_BACKGROUND_BLUE);
    PutAt(0, 0, L" EFI WORKSPACE - TEXT EDITOR ");

    SetColor(EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK);

    PutAt(0, 1, gCurrentFile);

    PutAt(0, 2,
        L"F2: Save   ESC: Back   INS: Insert mode");

    Position = 0;
    Line = 0;

    while (Position < gTextLength && Line < gTopLine) {
        if (gText[Position] == L'\n')
            Line++;

        Position++;
    }

    Y = 4;

    for (I = 0; I < EDITOR_ROWS && Y < gRows - 3; I++) {
        UINTN Start = Position;

        X = 0;

        SetColor(EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK);

        while (Position < gTextLength &&
               gText[Position] != L'\n' &&
               X < gColumns - 2) {

            Output[0] = gText[Position];
            Output[1] = 0;

            PutAt(X, Y, Output);

            Position++;
            X++;
        }

        if (Position < gTextLength &&
            gText[Position] == L'\n')
            Position++;

        Y++;

        if (Start == Position && Position >= gTextLength)
            break;
    }

    SetColor(EFI_LIGHTCYAN | EFI_BACKGROUND_BLACK);

    {
        CHAR16 Status[100];

        UnicodeSPrint(
            Status,
            sizeof(Status),
            L"Line %u  Column %u  Cursor %u",
            (UINT32)(GetLineNumber(gCursor) + 1),
            (UINT32)(GetLineColumn(gCursor) + 1),
            (UINT32)gCursor
        );

        PutAt(0, gRows - 2, Status);
    }

    {
        UINTN CursorLine = GetLineNumber(gCursor);
        UINTN CursorColumn = GetLineColumn(gCursor);

        if (CursorLine >= gTopLine &&
            CursorLine < gTopLine + EDITOR_ROWS) {

            UINTN ScreenY = 4 + CursorLine - gTopLine;

            if (ScreenY < gRows) {
                gST->ConOut->SetCursorPosition(
                    gST->ConOut,
                    CursorColumn < gColumns ?
                        CursorColumn : gColumns - 1,
                    ScreenY
                );
            }
        }
    }
}

/* ------------------------------------------------ */
/* Editor                                            */
/* ------------------------------------------------ */

VOID EditText(CHAR16 *Name)
{
    EFI_INPUT_KEY Key;
    EFI_EVENT Event;
    UINTN Index;
    BOOLEAN InsertMode = TRUE;
    EFI_STATUS Status;

    StrCpyS(gCurrentFile, MAX_NAME, Name);

    Status = LoadText(Name);

    if (EFI_ERROR(Status))
        return;

    while (TRUE) {
        DrawEditor();

        Event = gST->ConIn->WaitForKey;

        Status = gBS->WaitForEvent(
            1,
            &Event,
            &Index
        );

        if (EFI_ERROR(Status))
            continue;

        if (EFI_ERROR(GetKey(&Key)))
            continue;

        if (Key.ScanCode == SCAN_ESC)
            break;

        if (Key.ScanCode == SCAN_F2) {
            Status = SaveText(gCurrentFile);

            ClearScreen();

            if (EFI_ERROR(Status))
                Print(L"Save failed: %r\n", Status);
            else
                Print(L"Saved successfully.\n");

            gBS->Stall(700000);
            continue;
        }

        if (Key.ScanCode == SCAN_INSERT) {
            InsertMode = !InsertMode;
            continue;
        }

        if (Key.ScanCode == SCAN_UP) {
            MoveVertical(-1);
            continue;
        }

        if (Key.ScanCode == SCAN_DOWN) {
            MoveVertical(1);
            continue;
        }

        if (Key.ScanCode == SCAN_LEFT) {
            if (gCursor > 0)
                gCursor--;

            EnsureCursorVisible();
            continue;
        }

        if (Key.ScanCode == SCAN_RIGHT) {
            if (gCursor < gTextLength)
                gCursor++;

            EnsureCursorVisible();
            continue;
        }

        if (Key.ScanCode == SCAN_HOME) {
            gCursor = GetLineStart(gCursor);
            EnsureCursorVisible();
            continue;
        }

        if (Key.ScanCode == SCAN_END) {
            gCursor = GetLineEnd(gCursor);
            EnsureCursorVisible();
            continue;
        }

        if (Key.ScanCode == SCAN_PAGE_UP) {
            UINTN Column = GetLineColumn(gCursor);
            UINTN Line = GetLineNumber(gCursor);

            if (Line > EDITOR_ROWS)
                Line -= EDITOR_ROWS;
            else
                Line = 0;

            gCursor = PositionFromLineColumn(Line, Column);
            EnsureCursorVisible();
            continue;
        }

        if (Key.ScanCode == SCAN_PAGE_DOWN) {
            UINTN Column = GetLineColumn(gCursor);
            UINTN Line = GetLineNumber(gCursor);

            Line += EDITOR_ROWS;

            gCursor = PositionFromLineColumn(Line, Column);
            EnsureCursorVisible();
            continue;
        }

        if (Key.UnicodeChar == CHAR_BACKSPACE) {
            DeleteBeforeCursor();
            EnsureCursorVisible();
            continue;
        }

        if (Key.ScanCode == SCAN_DELETE) {
            DeleteAtCursor();
            continue;
        }

        if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
            InsertCharacter(L'\n');
            continue;
        }

        if (Key.UnicodeChar >= 32 &&
            Key.UnicodeChar < 127) {

            if (!InsertMode && gCursor < gTextLength) {
                gText[gCursor] = Key.UnicodeChar;
                gCursor++;
            } else {
                InsertCharacter(Key.UnicodeChar);
            }

            EnsureCursorVisible();
        }
    }
}

/* ------------------------------------------------ */
/* Open selected file                                */
/* ------------------------------------------------ */

VOID OpenSelected(VOID)
{
    FILE_ENTRY *Entry;

    if (gSelected >= gFileCount)
        return;

    Entry = &gFiles[gSelected];

    if (Entry->Attributes & EFI_FILE_DIRECTORY) {
        if (StrCmp(Entry->Name, L"..") == 0) {
            GoParent();
            return;
        }

        if (gPath[0])
            StrCatS(gPath, MAX_PATH, L"\\");

        StrCatS(gPath, MAX_PATH, Entry->Name);

        gSelected = 0;
        RefreshFiles();

        return;
    }

    if (IsEfiFile(Entry->Name)) {
        LaunchEFI(Entry->Name);
        RefreshFiles();
        return;
    }

    EditText(Entry->Name);

    RefreshFiles();
}

/* ------------------------------------------------ */
/* Main interface                                    */
/* ------------------------------------------------ */

VOID DrawInterface(VOID)
{
    UINTN I;
    UINTN Start;
    UINTN Y;
    CHAR16 Line[300];

    ClearScreen();

    SetColor(EFI_WHITE | EFI_BACKGROUND_BLUE);
    PutAt(0, 0, L" EFI WORKSPACE ");
    PutAt(55, 0, L"UEFI x64");

    SetColor(EFI_LIGHTCYAN | EFI_BACKGROUND_BLACK);
    PutAt(0, 2, L"FILESYSTEMS:");

    for (I = 0; I < gFsCount && I < 8; I++) {
        UnicodeSPrint(
            Line,
            sizeof(Line),
            L"[%s%u]",
            I == gFsIndex ? L"*" : L"FS",
            (UINT32)I
        );

        SetColor(
            I == gFsIndex ?
            EFI_YELLOW | EFI_BACKGROUND_BLUE :
            EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK
        );

        PutAt(14 + I * 8, 2, Line);
    }

    SetColor(EFI_WHITE | EFI_BACKGROUND_BLACK);

    UnicodeSPrint(
        Line,
        sizeof(Line),
        L"PATH: %s",
        gPath[0] ? gPath : L"\\"
    );

    PutAt(0, 3, Line);

    SetColor(EFI_LIGHTCYAN | EFI_BACKGROUND_BLACK);

    PutAt(0, 4, L"NAME");
    PutAt(43, 4, L"TYPE");
    PutAt(57, 4, L"SIZE");

    Start = (gSelected / VISIBLE_ROWS) * VISIBLE_ROWS;

    for (I = 0; I < VISIBLE_ROWS; I++) {
        UINTN N = Start + I;

        Y = 5 + I;

        if (Y >= gRows - 3)
            break;

        if (N >= gFileCount)
            continue;

        if (gFiles[N].Attributes & EFI_FILE_DIRECTORY) {
            UnicodeSPrint(
                Line,
                sizeof(Line),
                L"%-38s %-12s",
                gFiles[N].Name,
                L"<DIR>"
            );
        } else {
            UnicodeSPrint(
                Line,
                sizeof(Line),
                L"%-38s %-12s %lu",
                gFiles[N].Name,
                L"FILE",
                gFiles[N].Size
            );
        }

        SetColor(
            N == gSelected ?
            EFI_BLACK | EFI_BACKGROUND_LIGHTGRAY :
            EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK
        );

        PutAt(0, Y, Line);
    }

    SetColor(EFI_LIGHTGREEN | EFI_BACKGROUND_BLACK);

    PutAt(0, gRows - 3,
        L"ENTER: Open  UP/DOWN: Select  BACKSPACE: Parent");

    PutAt(0, gRows - 2,
        L"LEFT/RIGHT: Change filesystem  ESC: Exit");
}

/* ------------------------------------------------ */
/* Mouse                                             */
/* ------------------------------------------------ */

VOID ProcessMouse(VOID)
{
    EFI_SIMPLE_POINTER_STATE State;
    EFI_STATUS Status;
    BOOLEAN Click;

    if (!gMouse)
        return;

    Status = gMouse->GetState(gMouse, &State);

    if (EFI_ERROR(Status))
        return;

    gMouseX += (INT32)(State.RelativeMovementX / 1000);
    gMouseY += (INT32)(State.RelativeMovementY / 1000);

    if (gMouseX < 0) gMouseX = 0;
    if (gMouseY < 0) gMouseY = 0;

    if (gMouseX >= (INT32)gGop->Mode->Info->HorizontalResolution)
        gMouseX = gGop->Mode->Info->HorizontalResolution - 1;

    if (gMouseY >= (INT32)gGop->Mode->Info->VerticalResolution)
        gMouseY = gGop->Mode->Info->VerticalResolution - 1;

    Click = State.LeftButton && !gLeftDown;
    gLeftDown = State.LeftButton;

    if (!Click)
        return;

    {
        UINTN Col =
            (UINTN)gMouseX * gColumns /
            gGop->Mode->Info->HorizontalResolution;

        UINTN Row =
            (UINTN)gMouseY * gRows /
            gGop->Mode->Info->VerticalResolution;

        if (Row == 2 && Col >= 14) {
            UINTN Drive = (Col - 14) / 8;

            if (Drive < gFsCount && Drive < 8) {
                SelectFilesystem(Drive);
                RefreshFiles();
            }
        }

        if (Row >= 5 && Row < 5 + VISIBLE_ROWS) {
            UINTN Index =
                (gSelected / VISIBLE_ROWS) * VISIBLE_ROWS +
                Row - 5;

            if (Index < gFileCount) {
                if (Index == gSelected)
                    OpenSelected();
                else
                    gSelected = Index;
            }
        }
    }
}

/* ------------------------------------------------ */
/* Entry point                                       */
/* ------------------------------------------------ */

EFI_STATUS EFIAPI UefiMain(
    IN EFI_HANDLE ImageHandle,
    IN EFI_SYSTEM_TABLE *SystemTable
)
{
    EFI_STATUS Status;
    EFI_INPUT_KEY Key;
    EFI_EVENT Event;
    UINTN Mode;

    gImageHandle = ImageHandle;

    Status = gBS->LocateProtocol(
        &gEfiGraphicsOutputProtocolGuid,
        NULL,
        (VOID **)&gGop
    );

    if (EFI_ERROR(Status))
        return Status;

    Status = gBS->LocateHandleBuffer(
        ByProtocol,
        &gEfiSimpleFileSystemProtocolGuid,
        NULL,
        &gFsCount,
        &gFsHandles
    );

    if (EFI_ERROR(Status) || gFsCount == 0)
        return EFI_NOT_FOUND;

    gBS->LocateProtocol(
        &gEfiSimplePointerProtocolGuid,
        NULL,
        (VOID **)&gMouse
    );

    if (gMouse)
        gMouse->Reset(gMouse, FALSE);

    Mode = gST->ConOut->Mode->Mode;

    gST->ConOut->QueryMode(
        gST->ConOut,
        Mode,
        &gColumns,
        &gRows
    );

    if (gColumns < 65 || gRows < 23)
        return EFI_UNSUPPORTED;

    gMouseX = gGop->Mode->Info->HorizontalResolution / 2;
    gMouseY = gGop->Mode->Info->VerticalResolution / 2;

    Status = SelectFilesystem(0);

    if (EFI_ERROR(Status))
        return Status;

    RefreshFiles();

    Event = gST->ConIn->WaitForKey;

    while (TRUE) {
        DrawInterface();

        Status = gBS->CheckEvent(Event);

        if (!EFI_ERROR(Status)) {
            if (!EFI_ERROR(GetKey(&Key))) {

                if (Key.ScanCode == SCAN_ESC)
                    break;

                if (Key.ScanCode == SCAN_UP) {
                    if (gSelected > 0)
                        gSelected--;
                }

                if (Key.ScanCode == SCAN_DOWN) {
                    if (gSelected + 1 < gFileCount)
                        gSelected++;
                }

                if (Key.ScanCode == SCAN_LEFT) {
                    if (gFsIndex > 0) {
                        SelectFilesystem(gFsIndex - 1);
                        RefreshFiles();
                    }
                }

                if (Key.ScanCode == SCAN_RIGHT) {
                    if (gFsIndex + 1 < gFsCount) {
                        SelectFilesystem(gFsIndex + 1);
                        RefreshFiles();
                    }
                }

                if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN)
                    OpenSelected();

                if (Key.UnicodeChar == CHAR_BACKSPACE)
                    GoParent();
            }
        }

        ProcessMouse();

        gBS->Stall(20000);
    }

    if (gRoot)
        gRoot->Close(gRoot);

    if (gFsHandles)
        FreePool(gFsHandles);

    ClearScreen();

    return EFI_SUCCESS;
}
