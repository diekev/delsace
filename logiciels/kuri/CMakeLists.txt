# SPDX-License-Identifier: GPL-2.0-or-later
# The Original Code is Copyright (C) 2018-2022 Kévin Dietrich.

# ------------------------------------------------------------------------------

option(AVEC_ALEMBIC "Active la génération du module Alembic" OFF)
option(AVEC_IMAGE "Active la génération du module Image" OFF)
option(AVEC_OPENVDB "Active la génération du module OpenVDB" OFF)
option(AVEC_GVDB "Active la génération du module GVDB" OFF)
option(AVEC_COULISSE_LLVM "Active la coulisse LLVM" OFF)

# Nous avons besoin de GPerf pour générer les empreintes parfaites
# des lexèmes.
find_program(CHEMIN_GPERF NAMES gperf PATH_SUFFIXES GPerf GPerf/bin REQUIRED)
add_definitions(-DCHEMIN_GPERF="${CHEMIN_GPERF}")

if(AVEC_LLVM)
    find_package(LLVM REQUIRED)
    if(AVEC_COULISSE_LLVM)
        add_definitions(-DAVEC_COULISSE_LLVM)
        # À FAIRE : trouve ceux-ci de manière programmatique
        add_definitions(-DCOMPILATEUR_C_CLANG="clang-${LLVM_VERSION}")
        add_definitions(-DCOMPILATEUR_CXX_CLANG="clang++-${LLVM_VERSION}")
    endif()
endif()

# À FAIRE : trouve ceux-ci de manière programmatique
add_definitions(-DCOMPILATEUR_C_COULISSE_C="${CMAKE_C_COMPILER}")
add_definitions(-DCOMPILATEUR_CXX_COULISSE_C="${CMAKE_CXX_COMPILER}")

if(CMAKE_BUILD_TYPE MATCHES "Profile")
    add_definitions(-DTRACY_ENABLE)
endif()

# ------------------------------------------------------------------------------

set(RACINE_INSTALLATION kuri)

include(CTest)
enable_testing()

# Macro pour compiler un fichier d'entête C en un fichier .kuri pour pouvoir appeler les fonctions
# y définis dans les programmes Kuri.
macro(compile_interface_c __nom_projet__ __nom_bibliotheque__ __fichier_entete__ __nom_module__ __nom_fichier_genere__ __bibliotheques__)
    # Attend que Parcer est compilé.
    add_dependencies(${__nom_projet__} parcer)

    # Niveau d'indirection pour générer un fichier .kuri et l'installer puisque CMake ne connait pas
    # ce genre de fichier
    set(FICHIER_MODULE "")

    set(FICHIER_DESTINATION "/tmp/${__nom_fichier_genere__}.kuri")
    set(FICHIER_ENTETE "${CMAKE_CURRENT_SOURCE_DIR}/${__fichier_entete__}")

    add_custom_command(
        OUTPUT ${FICHIER_DESTINATION}
        COMMAND parcer "${FICHIER_ENTETE}" -b "${__nom_bibliotheque__}" -o "${FICHIER_DESTINATION}" -l ${__bibliotheques__}
        DEPENDS parcer "${FICHIER_ENTETE}"
        COMMENT "Génération de l'interface Kuri pour ${FICHIER_ENTETE}"
    )

list(APPEND FICHIER_MODULE ${FICHIER_DESTINATION})

# Attend que FICHIER_MODULE est disponible
add_custom_target(SOURCE_KURI_MODULE_${__nom_projet__} ALL DEPENDS "${FICHIER_MODULE}")

install(
    FILES "${FICHIER_MODULE}"
    DESTINATION ${RACINE_INSTALLATION}/modules/${__nom_module__}/)
endmacro(compile_interface_c)

macro(definis_bibliotheque __statique_ou_partagee__ __nom__ __nom_cible__ __sources__ __inclusions__ __bibliotheques__)
    add_library(${__nom_cible__} ${__statique_ou_partagee__} ${__sources__})
    target_include_directories(${__nom_cible__} PUBLIC ${__inclusions__})
    target_link_libraries(${__nom_cible__} ${__bibliotheques__})
    target_link_directories(${__nom_cible__} BEFORE PUBLIC ${CHEMIN_INSTALLATION})
    set_target_properties(${__nom_cible__} PROPERTIES OUTPUT_NAME ${__nom__})
    install(TARGETS ${__nom_cible__} DESTINATION ${CHEMIN_INSTALLATION})
endmacro()

# Compile un module C en une bibliothèque utilisable depuis le langage.
# Ceci compile une version statique, et une version dynamique de la bibliothèque, ainsi que l'interface Kuri pour le module.
macro(compile_module_c __nom__ __nom_interface__ __entete_interface__ __dossier__ __sources__ __inclusions__ __bibliotheques__)
    set(NOM_STATIQUE ${__nom__}_statique)
    set(NOM_DYNAMIQUE ${__nom__}_dynamique)

    set(CHEMIN_INSTALLATION ${RACINE_INSTALLATION}/modules/${__dossier__}/lib/x86_64-linux-gnu/)

    if(CMAKE_BUILD_TYPE MATCHES "Debug")
        set(NOM ${__nom__}_debogage)
    elseif(CMAKE_BUILD_TYPE MATCHES "Profile")
        set(NOM ${__nom__}_profile)
    else()
        set(NOM ${__nom__})
    endif()

    definis_bibliotheque(STATIC ${NOM} ${NOM_STATIQUE} "${__sources__}" "${__inclusions__}" "${__bibliotheques__}")
    definis_bibliotheque(SHARED ${NOM} ${NOM_DYNAMIQUE} "${__sources__}" "${__inclusions__}" "${__bibliotheques__}")
    set_property(TARGET ${NOM_DYNAMIQUE} PROPERTY POSITION_INDEPENDENT_CODE ON)

    # Compile l'interface, nous devons dépendre sur une cible de compilation,
    # prenons arbitrairement la cible statique
    compile_interface_c(${NOM_STATIQUE} ${__nom__} ${__entete_interface__} ${__dossier__} interface_${__nom_interface__} "${__bibliotheques__}")
endmacro()

add_subdirectory(adn)
add_subdirectory(arbre_syntaxique)
add_subdirectory(compilation)
add_subdirectory(executable)
add_subdirectory(exemples)
add_subdirectory(parsage)
add_subdirectory(representation_intermediaire)
add_subdirectory(r16)
add_subdirectory(statistiques)
add_subdirectory(structures)
add_subdirectory(tests)
add_subdirectory(tracy)
add_subdirectory(utilitaires)

if(AVEC_MODULES_C_KURI)
    add_subdirectory(modules_c/Exétron)
    add_subdirectory(modules_c/Géométrie3D)
    add_subdirectory(modules_c/Krypto)
    add_subdirectory(modules_c/Qt)

    if(AVEC_ALEMBIC)
        add_subdirectory(modules_c/Alembic)
    endif()

    if(AVEC_IMAGE)
        add_subdirectory(modules_c/Image)
    endif()

    if(AVEC_OPENVDB)
        add_subdirectory(modules_c/openvdb)
    endif()

    if(AVEC_GVDB)
        add_subdirectory(modules_c/GVDB)
    endif()
endif()


install(
    DIRECTORY modules
    DESTINATION ${RACINE_INSTALLATION}
)

##############################################################

macro(compile_fichier __nom_dossier__ __nom_fichier__)
    string(REPLACE "/" "_" NOM_DOSSIER ${__nom_dossier__})
    set(NOM_TEST compilation_${NOM_DOSSIER}_${__nom_fichier__})
    # Utilise CMAKE_CURRENT_LIST_DIR puisque ce fichier est inclus depuis un dossier n'étant pas parent.
    add_test(NAME ${NOM_TEST} COMMAND kuri ${CMAKE_CURRENT_LIST_DIR}/${__nom_dossier__}/${__nom_fichier__}.kuri)
    set_tests_properties(${NOM_TEST} PROPERTIES TIMEOUT 20)
endmacro()

macro(compile_fichier_avec_erreur __nom_dossier__ __nom_fichier__)
    string(REPLACE "/" "_" NOM_DOSSIER ${__nom_dossier__})
    set(NOM_TEST compilation_${NOM_DOSSIER}_${__nom_fichier__})
    # Utilise CMAKE_CURRENT_LIST_DIR puisque ce fichier est inclus depuis un dossier n'étant pas parent.
    add_test(NAME ${NOM_TEST} COMMAND kuri ${CMAKE_CURRENT_LIST_DIR}/${__nom_dossier__}/${__nom_fichier__}.kuri)
    set_tests_properties(${NOM_TEST} PROPERTIES WILL_FAIL TRUE TIMEOUT 20)
endmacro()

macro(compile_fichier_principale __nom_dossier__)
    compile_fichier(${__nom_dossier__} principale)
endmacro()

macro(execute_fichier __nom_dossier__ __nom_fichier__)
    compile_fichier(${__nom_dossier__} ${__nom_fichier__})
    set(NOM_TEST exécution_${__nom_dossier__}_${__nom_fichier__})
    add_test(NAME ${NOM_TEST} COMMAND ${CMAKE_CURRENT_LIST_DIR}/${__nom_dossier__}/${__nom_fichier__})
    set_tests_properties(${NOM_TEST} PROPERTIES TIMEOUT 20)
    set_tests_properties(${NOM_TEST} PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/${__nom_dossier__})
endmacro()

# compile_fichier(exemples/applications/BDD bdd)
compile_fichier_principale(exemples/applications/BDD)
execute_fichier(exemples/applications/BDD/spec test_specs_bdd)
compile_fichier_principale(exemples/applications/EditeurTexte)
compile_fichier_principale(exemples/applications/Eliza)
compile_fichier(exemples/applications/Tetris tetris)

compile_fichier(exemples/applications base64)
compile_fichier(exemples/applications calendrier_républicain)
compile_fichier(exemples/applications chemin_complet)
compile_fichier(exemples/applications cliente)
compile_fichier(exemples/applications crée_test_compilateur)
compile_fichier(exemples/applications dénormalisation)
compile_fichier(exemples/applications empreinte_parfaite)
compile_fichier(exemples/applications jeu_chaos)
compile_fichier(exemples/applications json)
compile_fichier(exemples/applications labyrinthe)
compile_fichier(exemples/applications serveuse)
compile_fichier(exemples/applications serveuse_ssl)
compile_fichier(exemples/applications sudoku)
compile_fichier(exemples/bibliotheques corde)
# compile_fichier(exemples/bibliotheques fichier_sauf)
compile_fichier(exemples/demos demo_ajoute_init_fini)
compile_fichier(exemples/demos demo_exécution)
compile_fichier(exemples/demos demo_expansion_argument_variadique)
compile_fichier(exemples/demos demo_info_type_fonction)
compile_fichier(exemples/demos demo_logement)
compile_fichier(exemples/demos demo_operateur_crochet)
compile_fichier(exemples/demos demo_operateur_point)
compile_fichier(exemples/demos demo_operateur_surcharge)
compile_fichier(exemples/demos demo_parséante)
compile_fichier(exemples/demos demo_pointeurs)
compile_fichier(exemples/demos demo_reel_hexadecimal)
compile_fichier(exemples/demos demo_retour_multiple)
compile_fichier(exemples/demos demo_si)
compile_fichier(exemples/demos demo_surcharge_fonctions)
compile_fichier(exemples/demos demo_syntax_appel_uniforme)
compile_fichier(exemples/demos demo_typage)
compile_fichier(exemples/tests test_accès_optionnel)
execute_fichier(exemples/tests test_ajoute_contexte)
compile_fichier(exemples/tests test_assert_dans_fonction)
compile_fichier(exemples/tests test_annotations)
execute_fichier(exemples/tests test_assignation_logique)
compile_fichier(exemples/tests test_boucle_pour)
compile_fichier(exemples/tests test_code_mort)
compile_fichier(exemples/tests test_corps_texte)
compile_fichier(exemples/tests test_compilatrice_exécute)
compile_fichier(exemples/tests test_chaines_littérales)
compile_fichier(exemples/tests test_couleur_terminal)
compile_fichier(exemples/tests test_cuisson)
compile_fichier(exemples/tests test_dessin_texte)
compile_fichier(exemples/tests test_eini)
execute_fichier(exemples/tests test_emploi)
execute_fichier(exemples/tests test_emploie_contexte)
compile_fichier(exemples/tests test_énum)
compile_fichier(exemples/tests test_énum_drapeau)
compile_fichier(exemples/tests test_erreur)
compile_fichier(exemples/tests test_erreur_compilation)
compile_fichier(exemples/tests test_insère)
compile_fichier(exemples/tests test_logement)
compile_fichier(exemples/tests test_macros)
compile_fichier(exemples/tests test_memoire)
compile_fichier(exemples/tests test_metaprogrammation)
compile_fichier(exemples/tests test_metaprogramme_imprime)
compile_fichier(exemples/tests test_moultfilage)
compile_fichier(exemples/tests test_operateur)
execute_fichier(exemples/tests test_opérateur_pour)
execute_fichier(exemples/tests test_opérateurs_surchargés)
compile_fichier(exemples/tests test_pivot)
compile_fichier(exemples/tests test_plage_boucle)
compile_fichier(exemples/tests test_polymorphisme)
compile_fichier(exemples/tests test_ppm)
compile_fichier(exemples/tests test_retours_multiple)
compile_fichier(exemples/tests test_si_statique)
compile_fichier(exemples/tests test_structure_anonyme)
compile_fichier(exemples/tests test_structure_poly)
compile_fichier(exemples/tests test_sys_fichier)
# compile_fichier(exemples/tests test_table_hachage)
execute_fichier(exemples/tests test_tableaux)
compile_fichier(exemples/tests test_transtypage_implicite)
compile_fichier(exemples/tests test_types_opaques)
compile_fichier(exemples/tests test_union)
compile_fichier(exemples/tests test_valeur_polymorphique_fonction)
compile_fichier(exemples/tests test_variables_multiples)
compile_fichier(exemples/tests test_virgule)
compile_fichier(exemples/tests tous_les_modules)
compile_fichier(modules/Alembic/Tests principale)
execute_fichier(modules/ArbreB/Programme principale)
compile_fichier(modules/BoiteFlexible/Test principale)
compile_fichier(modules/Bézier/Test principale)
compile_fichier(modules/Bézier/Test test_freetype_outline)
compile_fichier(modules/CréationFenêtre/exemple création_fenêtre)
compile_fichier(modules/CSS/Test principale)
compile_fichier(modules/Documentation/fichiers ex01_bonjour)
compile_fichier(modules/Documentation/fichiers ex02_inference)
compile_fichier(modules/Documentation/fichiers ex03_constance)
compile_fichier(modules/Documentation/fichiers ex04_tableau)
compile_fichier(modules/Documentation/fichiers ex05_fonc_variadique)
compile_fichier(modules/Documentation/fichiers ex06_introspection)
compile_fichier(modules/DWARF/Programmes décode_debug_line)
compile_fichier(modules/DWARF/Programmes vidange_debug_line)
compile_fichier(modules/ELF/Programme principale)
compile_fichier(modules/FontConfig/exemple test_fontconfig)
compile_fichier(modules/GHTML/test test_ghtml)
compile_fichier(modules/HTML/Autres entropisation)
compile_fichier(modules/HTML/Autres extraction)
compile_fichier(modules/HTML/Autres formattage)
compile_fichier(modules/HTML/Autres minification)
compile_fichier(modules/HTML/Autres parse_entite)
compile_fichier(modules/HTML/Autres stats_parsage)
compile_fichier(modules/HTML/Autres vérification)
compile_fichier(modules/HTML/Autres vue_html)
compile_fichier(modules/HTTP/Test principale)
compile_fichier(modules/IGUMI/TestConversionGLSL conversion_glsl)
execute_fichier(modules/JavaScript/Test js_test)
compile_fichier(modules/JavaScript/Programmes js)
compile_fichier(modules/JavaScript/Programmes js_gen)
compile_fichier(modules/JavaScript/Programmes principale)
compile_fichier(modules/JavaScript/Programmes trouve_et_compile_js)
compile_fichier(modules/Knota/Tests principale)
compile_fichier(modules/LABT/Programmes principale)
compile_fichier(modules/OpenGL/Registre programme)
compile_fichier(modules/OutilsMaintenance/Programmes formattage)
compile_fichier(modules/OutilsMaintenance/Programmes suppression_lignes_vides)
compile_fichier(modules/OutilsMaintenance/Programmes triage_imports)
compile_fichier(modules/ParsageCpp/Autres génère_test_littérales)
compile_fichier(modules/ParsageCpp/Autres génère_valeurs_macros_standard)
compile_fichier(modules/ParsageCpp/Tests test_préprocesseur)
compile_fichier(modules/StatHüs/Programmes serveuse)
compile_fichier(modules/StatHüs/Programmes cliente)
compile_fichier(modules/StructureDeTableaux/Test principale)
compile_fichier(modules/Temps/Test principale)
compile_fichier(modules/Unicode/Programme principale)
compile_fichier(modules/WebSocket/Tests cliente)
compile_fichier(modules/WebSocket/Tests serveuse)
compile_fichier(modules/X11/Test test_opengl)
compile_fichier(modules/X11/Test test_x11)

include(bugs/test_bugs.txt)

macro(ajoute_test_ri __nom_fichier__)
    add_test(NAME ${__nom_fichier__} COMMAND test_ri "${CMAKE_CURRENT_SOURCE_DIR}/exemples/tests/optimisations/${__nom_fichier__}.ri")
endmacro()

ajoute_test_ri(test-ri-enlignage-001)
ajoute_test_ri(test-ri-enlignage-002)
ajoute_test_ri(test-ri-suppression-variable-temp-001)

macro(ajoute_test_fsau __nom_fichier__)
    add_test(NAME ${__nom_fichier__} COMMAND test_fsau "${CMAKE_CURRENT_SOURCE_DIR}/exemples/tests/optimisations/${__nom_fichier__}.ri")
endmacro()

ajoute_test_fsau(fsau-001)
ajoute_test_fsau(fsau-boucle-pour-sur-scalaire-001)
ajoute_test_fsau(fsau-boucle-pour-sur-tableau-fixe-001)
ajoute_test_fsau(fsau-condition-constante-redondante-001)
ajoute_test_fsau(fsau-constantes-avec-si-001)
ajoute_test_fsau(fsau-constantes-sans-branches-001)
ajoute_test_fsau(fsau-propagation-indexage-001)
ajoute_test_fsau(fsau-surécriture-index-001)

if(CHEMIN_DELSACE_PRIVE)
    include(${CHEMIN_DELSACE_PRIVE}/CMakeLists.txt)
endif()
