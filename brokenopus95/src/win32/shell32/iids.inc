/* The interface identifiers the shell-side DLLs use (no uuid library is
 * linked). Included by exactly one .c file of each DLL, after <windows.h>
 * and the COM headers that declare these names. */
#define INF_OLE_IID(name, l) const IID name = { l, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } }
INF_OLE_IID(IID_IUnknown, 0x00000000);
INF_OLE_IID(IID_IClassFactory, 0x00000001);
INF_OLE_IID(IID_IMalloc, 0x00000002);
INF_OLE_IID(IID_IMarshal, 0x00000003);
INF_OLE_IID(IID_ILockBytes, 0x0000000A);
INF_OLE_IID(IID_IStorage, 0x0000000B);
INF_OLE_IID(IID_IStream, 0x0000000C);
INF_OLE_IID(IID_IEnumFORMATETC, 0x00000103);
INF_OLE_IID(IID_IPersistStream, 0x00000109);
INF_OLE_IID(IID_IPersistFile, 0x0000010B);
INF_OLE_IID(IID_IPersist, 0x0000010C);
INF_OLE_IID(IID_IDataObject, 0x0000010E);
INF_OLE_IID(IID_IDropSource, 0x00000121);
INF_OLE_IID(IID_IDropTarget, 0x00000122);
INF_OLE_IID(IID_IDispatch, 0x00020400);
INF_OLE_IID(IID_IShellFolder, 0x000214E6);
INF_OLE_IID(IID_IShellLinkA, 0x000214EE);
INF_OLE_IID(IID_IEnumIDList, 0x000214F2);
INF_OLE_IID(IID_IShellLinkW, 0x000214F9);
const IID IID_ISequentialStream = { 0x0C733A30, 0x2A1C, 0x11CE, { 0xAD, 0xE5, 0x00, 0xAA, 0x00, 0x44, 0x77, 0x3D } };
const IID IID_IErrorInfo = { 0x1CF2B120, 0x547D, 0x101B, { 0x8E, 0x65, 0x08, 0x00, 0x2B, 0x2B, 0xD1, 0x19 } };
const IID IID_ICreateErrorInfo = { 0x22F03340, 0x547D, 0x101B, { 0x8E, 0x65, 0x08, 0x00, 0x2B, 0x2B, 0xD1, 0x19 } };
const IID IID_IPicture = { 0x7BF80980, 0xBF32, 0x101A, { 0x8B, 0xBB, 0x00, 0xAA, 0x00, 0x30, 0x0C, 0xAB } };
const IID IID_IPictureDisp = { 0x7BF80981, 0xBF32, 0x101A, { 0x8B, 0xBB, 0x00, 0xAA, 0x00, 0x30, 0x0C, 0xAB } };
#undef INF_OLE_IID
#ifdef INF_WANT_GUID_NULL
const GUID GUID_NULL = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };
#endif
