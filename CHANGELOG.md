# Holyverb - historique des modifications

## 1.14.0 (26 déc. 2026)
- CHURCH retrouve son son d'origine, celui de la 1.8.2 : la reverb se lève derrière la note, sur toute la largeur stéréo, avec une longue queue qui garde sa lumière jusqu'au bout. Cathedral et Endless Church sonnent de nouveau comme avant.
- CHURCH : aucun bruit parasite quand on bouge DECAY, TONE ou la pédale d'expression, et le mode demande beaucoup moins au processeur.
- HALL et ROOM : la reverb s'ouvre de nouveau sur toute la largeur stéréo.
- Les autres modes ne changent pas.

## 1.13.0 (26 déc. 2026)
- CHURCH retrouve le son de la 1.10.0 : la reverb monte en douceur derrière la note, sur toute la largeur stéréo. Les presets Cathedral et Endless Church sonnent de nouveau comme avant.
- Les autres modes ne changent pas.
- CREDITS.txt : mis à jour, les lieux réels ne servent plus qu'aux modes HALL et ROOM.

## 1.12.1 (25 déc. 2026)
- Une taille de fenêtre changée à la main (menu Plugin Size ou coin tiré à la souris) vaut tant que la session est ouverte, même si la fenêtre est fermée puis rouverte. Elle n'est plus enregistrée : à la réouverture du projet, la fenêtre est à la taille par défaut.

## 1.12.0 (25 déc. 2026)
- La fenêtre s'ouvre tout de suite à la bonne taille : la taille par défaut choisie, jamais une autre avant.
- Une taille changée dans une fenêtre (menu Plugin Size ou coin tiré à la souris) est gardée, à la taille exacte, et enregistrée avec le projet.
- Default Size : une taille par défaut pour ce plugin (This Plugin) ou pour tous les plugins NINE HANDS | DSP (All My Plugins). Le dernier choix gagne : il s'applique à toutes les fenêtres, dans tous les projets.
- Un preset rappelé ou une annulation ne change jamais la taille d'une fenêtre.

## 1.11.0 (25 déc. 2026)
- CHURCH, HALL et ROOM : le début de la reverb est maintenant celui de vrais lieux (la cathédrale de York, l'église St Patrick de Patrington et une cage d'escalier de l'université de York). L'espace est là dès la note, le jeu reste plus lisible, et la queue prend le relais sans couture.
- CHURCH, HALL et ROOM : les aigus s'éteignent comme dans un vrai lieu, même sur les longues queues ; les graves sont mieux centrés et la reverb se tient mieux en mono.
- PLATE : attaque plus présente ; quand on monte DECAY, les aigus restent soyeux et les graves s'épanouissent, comme sur une vraie plaque de studio.
- DECAY : plus aucun bruit parasite quand on le bouge en jouant (potard, automation, pédale d'expression).
- SHIMMER, MOD, LOFI et SPRING : même son qu'avant.
- Mêmes commandes, mêmes presets, mêmes durées et mêmes niveaux.
- CREDITS.txt : auteurs et licence des mesures faites dans les lieux réels.

## 1.10.0 (25 déc. 2026)
- Presets dans un dossier : Load User Preset, Save User Preset et Preset Folder (clic sur la barre de presets ou clic droit) enregistrent et chargent autant de presets que voulu dans le dossier choisi, sous-dossiers compris. Un dossier par pédale, ou un seul pour toutes les pédales.
- Les anciens presets User 1 à 9 sont repris automatiquement dans ce dossier.
- Barre de presets : les flèches ◀ ▶ restent toujours affichées, même pendant un réglage, et parcourent les presets d'usine puis ceux du dossier.
- Le menu des presets s'ouvre centré sur la barre.
- L'écran des presets n'est plus jamais vide : le nom du preset reste affiché, suivi de « * » dès qu'un réglage a changé.
- Taille par défaut de la fenêtre : elle est gardée dans tous les cas (projet rouvert, chaîne ou preset rappelé), et les fenêtres déjà ouvertes la suivent.
- Menus communs avec une majuscule à chaque mot.

## 1.9.0 (25 déc. 2026)
- Qualité audio : les 8 reverbs sont entièrement refaites. Queues plus denses et plus lisses, sans résonance métallique ni répétition audible ; les aigus s'éteignent naturellement avant les graves.
- CHURCH, HALL, ROOM : la reverb s'installe en douceur derrière l'attaque, avec un vrai sens de l'espace ; graves plus nets.
- PLATE : attaque immédiate et brillante, queue soyeuse.
- SPRING : « boing » et rebonds réalistes, son plus ample.
- SHIMMER : l'octave est maintenant juste sur toutes les notes et tous les accords, et elle s'adoucit en montant.
- MOD : chorus d'ensemble large, qui ne désaccorde plus la queue.
- LOFI : la queue ne se coupe plus sur les notes jouées doucement ; ondulation de bande et grain plus musicaux.
- Entrée stéréo : l'image gauche / droite est conservée dans le début de la reverb.
- Changement de mode ou de preset : la reverb précédente finit de résonner (TAILS en haut) au lieu d'être coupée.
- PRE DELAY, TONE et DECAY se règlent en jouant sans glissement de hauteur ni bruit.
- Le plugin ne consomme presque plus rien quand on ne joue pas.
- Mêmes commandes, mêmes presets, mêmes durées ; niveau plus régulier quand on tourne DECAY.

## 1.8.2 (20 déc. 2026)
- Nom de fabricant « Nine Hands DSP » au lieu de « NINE HANDS | DSP » : REAPER range désormais le plugin dans le dossier « Nine Hands DSP » (il coupait l'ancien nom au « | » et affichait « NINE HANDS »). Les projets existants retrouvent le plugin normalement.

## 1.8.1 (30 nov. 2026)
- Taille de la fenetre : a chaque ouverture d'un projet, d'une chaine ou d'un preset, la fenetre s'ouvre a la taille par defaut choisie (clic droit > Plugin size > Default size). Une taille choisie pour une seule fenetre reste valable jusqu'a la fermeture de REAPER.

