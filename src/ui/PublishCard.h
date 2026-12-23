#pragma once
// Carte de validation d'une publication : ce qu'elle garde à l'écran d'une image à l'autre, par projet. Les règles
// (boutons, accord, textes) sont dans app/DashModel ; le dessin dans PublishCard.cpp.
#include <cstdint>

#include "app/DashModel.h"

namespace app {

struct PublishCardState {
    PublishGate gate;
    bool followed = false;   // envoi demandé ici : la demande reste listée jusqu'à « Fermer »
    int64_t closedAt = 0;    // date du résultat fermé
    double refusedUntil = 0; // « rien n'a été envoyé », un court instant
    double ghCheckedAt = -1e9;
    bool ghFound = false;
};

}  // namespace app
