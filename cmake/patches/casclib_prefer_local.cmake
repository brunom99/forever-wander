# Patch CascLib : un même FileDataID peut apparaître plusieurs fois dans le ROOT (variantes avec
# des flags de contenu différents). CascLib garde la première rencontrée, même si elle n'est pas
# installée localement, alors qu'une autre variante l'est. Exemple sur WoW Forever : les
# textures des tilesets (FileDataID 187138...) sont alors illisibles.
# Correctif : si la variante déjà retenue n'est pas locale et que la nouvelle l'est, on la remplace.
set(FILE "src/common/FileTree.cpp")
file(READ "${FILE}" CONTENT)
set(OLD "            // Increment the number of references
            pCKeyEntry->RefCount++;
        }
    }
    return pFileNode;")
set(NEW "            // Increment the number of references
            pCKeyEntry->RefCount++;
        }
    }
    // forever-wander patch: prefer a variant whose data is available locally
    else if(!(pFileNode->pCKeyEntry->Flags & CASC_CE_FILE_IS_LOCAL) && (pCKeyEntry->Flags & CASC_CE_FILE_IS_LOCAL))
    {
        pFileNode->pCKeyEntry->RefCount--;
        pFileNode->pCKeyEntry = pCKeyEntry;
        pCKeyEntry->RefCount++;
        SetExtras(pFileNode, FileDataId, LocaleFlags, ContentFlags);
    }
    return pFileNode;")
string(FIND "${CONTENT}" "forever-wander patch" ALREADY)
if(ALREADY EQUAL -1)
    string(FIND "${CONTENT}" "${OLD}" FOUND)
    if(FOUND EQUAL -1)
        message(FATAL_ERROR "Patch CascLib : code attendu introuvable dans ${FILE}")
    endif()
    string(REPLACE "${OLD}" "${NEW}" CONTENT "${CONTENT}")
    file(WRITE "${FILE}" "${CONTENT}")
endif()
